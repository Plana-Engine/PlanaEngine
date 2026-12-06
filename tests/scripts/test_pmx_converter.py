#!/usr/bin/env python3
"""Round-trip test for scripts/pmx_reader.py + scripts/convert_pmx_to_gltf.py (CTest `plana_pmx_converter_test`).

Writes a tiny procedural PMX 2.0 model (two leg IK chains with knee limits, one append bone, three rigid
bodies, two joints, vertex / nested group / flip / bone / material morphs), reads it back, converts it, and
checks the MMD rig data the cooker and the MMD IK / SpringBone work rely on. Also decodes small BMP / TGA images
through scripts/bmp_tga_to_png.py (the converter turns those MMD textures into PNG). Standard library only.
"""

import contextlib
import io
import json
import math
import os
import struct
import subprocess
import sys
import tempfile
import types
import unittest
import zlib

sys.dont_write_bytecode = True
SCRIPTS_DIRECTORY = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts")
sys.path.insert(0, os.path.abspath(SCRIPTS_DIRECTORY))
import bmp_tga_to_png  # noqa: E402
import convert_pmx_to_gltf  # noqa: E402
from pmx_reader import read_pmx  # noqa: E402


class PmxWriter:
    """Little-endian PMX 2.0 writer: UTF-16 text, 4-byte indices everywhere (simplest legal sizes)."""

    def __init__(self):
        self.data = bytearray()

    def pack(self, struct_format, *values):
        self.data += struct.pack("<" + struct_format, *values)

    def text(self, value):
        raw = value.encode("utf-16-le")
        self.pack("i", len(raw))
        self.data += raw

    def index(self, value):
        self.pack("i", value)

    def vector(self, values):
        self.pack(f"{len(values)}f", *values)


# (name, position, parent, layer, flags, extra) — extra keys: tail, append=(source, ratio), ik=(target, loops,
# limit, [(link, (min, max) or None)])
DEG = math.pi / 180.0
BONES = [
    ("センター", (0, 8, 0), -1, 0, 0x001E, {}),
    ("腰", (0, 10, 0), 0, 0, 0x001E, {}),
    ("左足", (1, 9.5, 0), 1, 0, 0x001E, {}),
    ("左ひざ", (1, 5, -0.2), 2, 0, 0x001E, {}),
    ("左足首", (1, 1, 0), 3, 0, 0x001E, {}),
    ("右足", (-1, 9.5, 0), 1, 0, 0x001E, {}),
    ("右ひざ", (-1, 5, -0.2), 5, 0, 0x001E, {}),
    ("右足首", (-1, 1, 0), 6, 0, 0x001E, {}),
    (
        "左足ＩＫ",
        (1, 1, 0),
        0,
        1,
        0x003E,
        {"ik": (4, 40, 2.0, [(3, ((-180 * DEG, 0, 0), (-0.5 * DEG, 0, 0))), (2, None)])},
    ),
    (
        "右足ＩＫ",
        (-1, 1, 0),
        0,
        1,
        0x003E,
        {"ik": (7, 40, 2.0, [(6, ((-180 * DEG, 0, 0), (-0.5 * DEG, 0, 0))), (5, None)])},
    ),
    ("左ひざ補助", (1, 5, 0), 3, 2, 0x001E | 0x0100 | 0x0080 | 0x1000, {"append": (3, 0.5)}),
]
MORPHS = [
    # (name, panel, kind, payload)
    ("あ", 3, 1, [(0, (0.0, 1.0, 0.0)), (1, (0.0, 1.0, -0.5))]),
    ("い", 3, 1, [(2, (1.0, 0.0, 0.0))]),
    ("まばたき", 1, 1, [(1, (0.0, -0.5, 0.0))]),
    ("笑い", 1, 0, [(2, 0.5), (0, 0.25)]),  # group of vertex morphs
    ("にっこり", 1, 0, [(3, 0.5), (1, 1.0)]),  # nested group: 0.5 * 笑い + い
    ("切替", 4, 9, [(0, 1.0)]),
    ("腰回し", 4, 2, [(1, (0.0, 0.0, 1.0), (0.0, 0.0, 0.0, 1.0))]),
    ("材質", 4, 8, [(-1, 1)]),
]
RIGID_BODIES = [
    # (name, bone, group, mask, shape, size, position, rotation, mode)
    ("頭", 1, 0, 0xFFFE, 0, (1.0, 0, 0), (0, 12, 0), (0, 0, 0), 0),
    ("髪1", 1, 2, 0xFFFB, 1, (0.5, 1.0, 0.25), (0, 11, 1), (0.1, 0.2, 0.3), 1),
    ("髪2", 2, 2, 0xFFFB, 2, (0.3, 2.0, 0), (0, 9, 1), (0, 0, 0), 2),
]
JOINTS = [
    (
        "髪1-頭",
        0,
        1,
        (0, 11.5, 1),
        (0, 0, 0),
        (0, 0, -1),
        (0, 0, 2),
        (-0.5, -0.25, -1),
        (0.5, 0.75, 1),
        (0, 0, 0),
        (10, 20, 30),
    ),
    ("髪2-髪1", 1, 2, (0, 10, 1), (0, 0, 0), (0, 0, 0), (0, 0, 0), (-0.1, 0, 0), (0.1, 0, 0), (0, 0, 0), (0, 0, 0)),
]


def write_test_pmx(path):
    w = PmxWriter()
    w.data += b"PMX "
    w.pack("f", 2.0)
    w.pack("B", 8)
    w.pack("8B", 0, 0, 4, 4, 4, 4, 4, 4)  # UTF-16, no extra UVs, 4-byte vertex/texture/material/bone/morph/rigid
    for text in ("テスト", "test", "", ""):
        w.text(text)

    vertices = [((0, 10, 0), 1), ((1, 5, 0), 3), ((-1, 5, 0), 6), ((0, 12, 0), 1)]
    w.pack("i", len(vertices))
    for position, bone in vertices:
        w.vector(position)
        w.vector((0, 0, -1))
        w.vector((0.5, 0.5))
        w.pack("B", 0)
        w.index(bone)
        w.pack("f", 1.0)
    w.pack("i", 6)
    for vertex in (0, 1, 2, 0, 2, 3):
        w.index(vertex)
    w.pack("i", 0)  # textures

    w.pack("i", 1)
    w.text("体")
    w.text("body")
    w.vector((0.8, 0.8, 0.8, 1.0))
    w.vector((0, 0, 0))
    w.pack("f", 5.0)
    w.vector((0.5, 0.5, 0.5))
    w.pack("B", 0x10)
    w.vector((0, 0, 0, 1))
    w.pack("f", 1.0)
    w.index(-1)
    w.index(-1)
    w.pack("B", 0)
    w.pack("B", 1)
    w.pack("B", 0)
    w.text("")
    w.pack("i", 6)

    w.pack("i", len(BONES))
    for name, position, parent, layer, flags, extra in BONES:
        w.text(name)
        w.text("")
        w.vector(position)
        w.index(parent)
        w.pack("i", layer)
        w.pack("H", flags)
        w.vector((0, 0, 0))  # tail offset (flag 0x0001 clear)
        if "append" in extra:
            w.index(extra["append"][0])
            w.pack("f", extra["append"][1])
        if "ik" in extra:
            target, loops, limit, links = extra["ik"]
            w.index(target)
            w.pack("i", loops)
            w.pack("f", limit)
            w.pack("i", len(links))
            for link, limits in links:
                w.index(link)
                w.pack("B", 1 if limits else 0)
                if limits:
                    w.vector(limits[0])
                    w.vector(limits[1])

    w.pack("i", len(MORPHS))
    for name, panel, kind, payload in MORPHS:
        w.text(name)
        w.text("")
        w.pack("B", panel)
        w.pack("B", kind)
        w.pack("i", len(payload))
        for item in payload:
            if kind == 1:
                w.index(item[0])
                w.vector(item[1])
            elif kind in (0, 9):
                w.index(item[0])
                w.pack("f", item[1])
            elif kind == 2:
                w.index(item[0])
                w.vector(item[1])
                w.vector(item[2])
            elif kind == 8:
                w.index(item[0])
                w.pack("B", item[1])
                w.vector([0.25] * 28)

    w.pack("i", 1)  # display frames
    w.text("Root")
    w.text("Root")
    w.pack("B", 1)
    w.pack("i", 2)
    w.pack("B", 0)
    w.index(0)
    w.pack("B", 1)
    w.index(0)

    w.pack("i", len(RIGID_BODIES))
    for name, bone, group, mask, shape, size, position, rotation, mode in RIGID_BODIES:
        w.text(name)
        w.text("")
        w.index(bone)
        w.pack("B", group)
        w.pack("H", mask)
        w.pack("B", shape)
        w.vector(size)
        w.vector(position)
        w.vector(rotation)
        w.vector((1.0, 0.5, 0.5, 0.0, 0.5))
        w.pack("B", mode)

    w.pack("i", len(JOINTS))
    for name, rigid_a, rigid_b, *vectors in JOINTS:
        w.text(name)
        w.text("")
        w.pack("B", 0)
        w.index(rigid_a)
        w.index(rigid_b)
        for vector in vectors:
            w.vector(vector)

    with open(path, "wb") as handle:
        handle.write(bytes(w.data))


def close(a, b, tolerance=1e-5):
    return all(abs(x - y) <= tolerance for x, y in zip(a, b, strict=False)) and len(a) == len(b)


class PmxRoundTripTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary_directory = tempfile.TemporaryDirectory()
        cls.pmx_path = os.path.join(cls.temporary_directory.name, "test.pmx")
        write_test_pmx(cls.pmx_path)
        cls.model = read_pmx(cls.pmx_path)
        cls.output_directory = os.path.join(cls.temporary_directory.name, "converted")
        # The log names Japanese materials, which a non-UTF-8 test console (cp949) cannot print.
        with contextlib.redirect_stdout(io.StringIO()):
            convert_pmx_to_gltf.convert(cls.pmx_path, cls.output_directory, "test_model", set())
        with open(os.path.join(cls.output_directory, "test_model.gltf"), encoding="utf-8") as handle:
            cls.gltf = json.load(handle)
        with open(os.path.join(cls.output_directory, "test_model.cook.json"), encoding="utf-8") as handle:
            cls.sidecar = json.load(handle)
        cls.rig = cls.gltf["extras"]["mmd"]

    @classmethod
    def tearDownClass(cls):
        cls.temporary_directory.cleanup()

    def test_command_line_runs_in_a_non_utf8_code_page(self):
        # Korean Windows pipes stdout as cp949, which has no code point for some Japanese material names.
        environment = dict(os.environ, PYTHONIOENCODING="cp949", PYTHONUTF8="0")
        output_directory = os.path.join(self.temporary_directory.name, "converted_cp949")
        script = os.path.join(SCRIPTS_DIRECTORY, "convert_pmx_to_gltf.py")
        arguments = [
            sys.executable,
            "-B",
            script,
            "--input",
            self.pmx_path,
            "--output",
            output_directory,
            "--name",
            "test_model",
        ]
        result = subprocess.run(arguments, env=environment, capture_output=True, check=False)
        self.assertEqual(result.returncode, 0, result.stderr.decode("cp949", errors="replace"))
        self.assertTrue(os.path.isfile(os.path.join(output_directory, "test_model.gltf")))

    def test_reader_parses_every_section(self):
        model = self.model
        self.assertEqual(len(model.bones), len(BONES))
        self.assertEqual(len(model.morphs), len(MORPHS))
        self.assertEqual(len(model.display_frames), 1)
        self.assertEqual(len(model.rigid_bodies), 3)
        self.assertEqual(len(model.joints), 2)
        left_ik = model.bones[8].ik
        self.assertIsNotNone(left_ik)
        self.assertEqual((left_ik.target, left_ik.loop_count), (4, 40))
        self.assertAlmostEqual(left_ik.limit_angle, 2.0, places=6)
        self.assertEqual([link.bone for link in left_ik.links], [3, 2])
        self.assertTrue(left_ik.links[0].has_limit)
        self.assertFalse(left_ik.links[1].has_limit)
        helper = model.bones[10]
        self.assertEqual((helper.append_parent, helper.layer), (3, 2))
        self.assertTrue(helper.append_rotation and helper.append_local and helper.after_physics)
        self.assertFalse(helper.append_translation)
        self.assertEqual(model.morphs[3].group_offsets, [(2, 0.5), (0, 0.25)])
        self.assertEqual(len(model.morphs[7].material_offsets), 1)
        self.assertEqual(model.morphs[7].material_offsets[0].material, -1)
        self.assertEqual(model.rigid_bodies[2].mode, 2)
        self.assertEqual(model.joints[1].rigid_b, 2)

    def test_nodes_keep_original_bone_names(self):
        names = {node["extras"]["mmd"]["name"]: node["name"] for node in self.gltf["nodes"] if "extras" in node}
        self.assertEqual(names["左ひざ"], "LeftLowerLeg")
        self.assertEqual(names["左足ＩＫ"], "mmd_8")
        self.assertEqual(len(names), len(BONES))

    def test_ik_chains_use_nodes_and_mirrored_limits(self):
        ik = self.rig["ik"]
        self.assertEqual(len(ik), 2)
        left = ik[0]
        self.assertEqual(left["name"], "左足ＩＫ")
        self.assertEqual(left["node"], 9)  # node 0 is the synthetic root
        self.assertEqual(left["target"], 5)
        self.assertEqual([link["node"] for link in left["links"]], [4, 3])
        # Knee range [-180, -0.5] deg on X becomes [0.5, 180] deg once Z is mirrored.
        self.assertTrue(close(left["links"][0]["limit_min"], [0.5 * DEG, 0.0, 0.0]))
        self.assertTrue(close(left["links"][0]["limit_max"], [180 * DEG, 0.0, 0.0]))
        self.assertNotIn("limit_min", left["links"][1])
        self.assertEqual(bytes.fromhex(self.rig["bones"][0]["name_sjis"]), "センター".encode("cp932"))
        layers = {bone["name"]: (bone["layer"], bone["after_physics"]) for bone in self.rig["bones"]}
        self.assertEqual(layers["右足ＩＫ"], (1, False))
        self.assertEqual(layers["左ひざ補助"], (2, True))

    def test_append_bone(self):
        self.assertEqual(
            self.rig["append"],
            [
                {
                    "node": 11,
                    "name": "左ひざ補助",
                    "source": 4,
                    "ratio": 0.5,
                    "rotation": True,
                    "translation": False,
                    "local": True,
                }
            ],
        )

    def test_rigid_bodies_and_joints_in_engine_frame(self):
        bodies = self.rig["rigid_bodies"]
        self.assertEqual([body["shape"] for body in bodies], ["sphere", "box", "capsule"])
        self.assertEqual([body["mode"] for body in bodies], ["kinematic", "dynamic", "dynamic_bone_aligned"])
        self.assertTrue(close(bodies[0]["size"], [0.08]))
        self.assertTrue(close(bodies[1]["size"], [0.04, 0.08, 0.02]))
        self.assertTrue(close(bodies[2]["size"], [0.024, 0.16]))
        self.assertTrue(close(bodies[1]["position"], [0.0, 0.88, -0.08]))
        self.assertTrue(close(bodies[1]["rotation"], [-0.1, -0.2, 0.3]))
        self.assertEqual(bodies[1]["node"], 2)
        # Masks are "collides with" bits; MMD's non-collision checkboxes clear them (here each body's own group).
        self.assertEqual(bodies[0]["collides_with"], list(range(1, 16)))
        self.assertEqual(bodies[1]["collides_with"], [0, 1] + list(range(3, 16)))
        joint = self.rig["joints"][0]
        self.assertEqual((joint["rigid_a"], joint["rigid_b"]), (0, 1))
        self.assertTrue(close(joint["translation_min"], [0.0, 0.0, -0.16]))
        self.assertTrue(close(joint["translation_max"], [0.0, 0.0, 0.08]))
        self.assertTrue(close(joint["rotation_min"], [-0.5, -0.75, -1.0]))
        self.assertTrue(close(joint["rotation_max"], [0.5, 0.25, 1.0]))
        self.assertTrue(close(joint["spring_rotation"], [10.0, 20.0, 30.0]))

    def test_morph_table_and_group_expansion(self):
        mesh = self.gltf["meshes"][0]
        self.assertEqual(mesh["extras"]["targetNames"], ["あ", "い", "まばたき"])
        morphs = {morph["name"]: morph for morph in self.rig["morphs"]}
        self.assertEqual(morphs["い"]["target"], 1)
        self.assertEqual(morphs["笑い"]["kind"], "group")
        self.assertEqual(morphs["笑い"]["target_weights"], {"0": 0.25, "2": 0.5})
        # にっこり = 0.5 * (0.5 * まばたき + 0.25 * あ) + 1.0 * い
        self.assertEqual(morphs["にっこり"]["target_weights"], {"0": 0.125, "1": 1.0, "2": 0.25})
        self.assertEqual(morphs["切替"]["kind"], "flip")
        self.assertEqual(morphs["腰回し"]["bones"][0]["node"], 2)
        self.assertTrue(close(morphs["腰回し"]["bones"][0]["translation"], [0.0, 0.0, -0.08]))
        self.assertEqual(morphs["材質"]["materials"][0]["material"], -1)
        self.assertEqual(morphs["材質"]["materials"][0]["operation"], "add")

    def test_sidecar_summary(self):
        self.assertEqual(
            self.sidecar["mmd"],
            {"bones": len(BONES), "ik": 2, "append": 1, "rigid_bodies": 3, "joints": 2, "morphs": len(MORPHS)},
        )
        self.assertTrue(self.sidecar["outline_normals"])

    def test_dynamic_rigid_bodies_become_spring_chains(self):
        spring_extension = self.gltf["extensions"]["VRMC_springBone"]
        self.assertEqual(self.gltf["extensionsUsed"], ["VRMC_springBone"])
        # 頭 (kinematic sphere on 腰) is the only collider: offset is the body center in 腰's node space.
        self.assertEqual(
            spring_extension["colliders"],
            [{"node": 2, "shape": {"sphere": {"offset": [0.0, 0.16, 0.0], "radius": 0.08}}}],
        )
        self.assertEqual(spring_extension["colliderGroups"], [{"name": "mmd_group_0", "colliders": [0]}])
        # 腰 (髪1) -> 左足 (髪2) -> 左ひざ (first child, tail only).
        self.assertEqual(len(spring_extension["springs"]), 1)
        spring = spring_extension["springs"][0]
        self.assertEqual([joint["node"] for joint in spring["joints"]], [2, 3, 4])
        # The chain root body (mask 0xFFFB) collides with every group but its own, so the head group is attached.
        self.assertEqual(spring["colliderGroups"], [0])
        first, second, tail = spring["joints"]
        self.assertAlmostEqual(first["hitRadius"], 0.02)  # box -> smallest half extent
        self.assertAlmostEqual(first["stiffness"], 0.7)  # mean |spring_rotation| 20
        self.assertAlmostEqual(first["dragForce"], 0.45)  # angular damping 0.5
        self.assertAlmostEqual(first["extras"]["plana"]["maxAngle"], 1.0)
        self.assertAlmostEqual(second["hitRadius"], 0.024)
        self.assertAlmostEqual(second["stiffness"], 0.5)
        self.assertAlmostEqual(second["extras"]["plana"]["maxAngle"], 0.1)
        self.assertNotIn("extras", tail)


def make_body(bone, mode, shape=0, size=(1.0, 0.0, 0.0), position=(0, 0, 0), rotation=(0, 0, 0), group=0, mask=0xFFFF):
    return types.SimpleNamespace(
        bone=bone,
        mode=mode,
        shape=shape,
        size=size,
        position=position,
        rotation=rotation,
        group=group,
        collision_mask=mask,
        angular_damping=0.9,
    )


def make_bone(name, parent, position):
    return types.SimpleNamespace(name=name, parent=parent, position=position)


class RigidSpringTest(unittest.TestCase):
    def build(self, bones, bodies, joints=()):
        model = types.SimpleNamespace(bones=bones, rigid_bodies=bodies, joints=list(joints))
        names = [f"b{index}" for index in range(len(bones))]
        return convert_pmx_to_gltf.build_spring_extension(model, [index + 1 for index in range(len(bones))], names)

    def test_colliders_containing_rest_tails_are_kept(self):
        bones = [
            make_bone("頭", -1, (0, 10, 0)),
            make_bone("髪", 0, (0, 9, 1)),
            make_bone("髪先", 1, (0, 7, 1)),
            make_bone("下半身", -1, (0, 6, 0)),
        ]
        bodies = [
            make_body(0, 0, 0, (0.5, 0, 0), (0, 10, 0), group=0),  # head sphere: clear of the hair
            make_body(3, 0, 0, (2.0, 0, 0), (0, 6.5, 0.5), group=1),  # hip sphere containing the hair tip
            make_body(1, 1, 2, (0.2, 1.0, 0), (0, 8, 1), group=2),
        ]
        extension = self.build(bones, bodies)
        self.assertEqual([group["name"] for group in extension["colliderGroups"]], ["mmd_group_0", "mmd_group_1"])
        # The hip group keeps colliding although it contains the hair tip: the solver allows the bind-pose overlap.
        self.assertEqual(extension["springs"][0]["colliderGroups"], [0, 1])
        # No PMX joint: unlimited swing, minimum stiffness.
        self.assertNotIn("extras", extension["springs"][0]["joints"][0])
        self.assertAlmostEqual(extension["springs"][0]["joints"][0]["stiffness"], 0.5)
        self.assertAlmostEqual(extension["springs"][0]["joints"][0]["dragForce"], 0.65)

    def test_link_side_strands_ties_named_neighbor_chains(self):
        # Hips with two skirt strands and a coat strand; sideways joints tie skirt-skirt and skirt-coat.
        bones = [
            make_bone("下半身", -1, (0, 10, 0)),
            make_bone("Q_0", 0, (0, 9, 1)),
            make_bone("Q_0先", 1, (0, 6, 1)),
            make_bone("Q_1", 0, (1, 9, 1)),
            make_bone("Q_1先", 3, (1, 6, 1)),
            make_bone("BX_0", 0, (2, 9, 1)),
            make_bone("BX_0先", 5, (2, 6, 1)),
        ]
        bodies = [make_body(0, 0), make_body(1, 1), make_body(3, 1), make_body(5, 1)]
        joints = [
            types.SimpleNamespace(
                rigid_a=a, rigid_b=b, rotation_min=(-1, 0, 0), rotation_max=(1, 0, 0), spring_rotation=(0, 0, 0)
            )
            for a, b in ((0, 1), (0, 2), (0, 3), (1, 2), (2, 3))
        ]
        extension = self.build(bones, bodies, joints)
        model = types.SimpleNamespace(bones=bones, rigid_bodies=bodies, joints=joints)
        convert_pmx_to_gltf.link_side_strands(model, [index + 1 for index in range(len(bones))], extension, "Q_")
        sides = {
            joint["node"]: joint.get("extras", {}).get("plana", {}).get("sideJoints")
            for spring in extension["springs"]
            for joint in spring["joints"]
        }
        self.assertEqual((sides[2], sides[4], sides[6]), ([4], [2], None))

    def test_box_and_capsule_colliders_follow_body_rotation(self):
        bones = [make_bone("腕", -1, (0, 0, 0)), make_bone("袖", 0, (5, 0, 0)), make_bone("袖先", 1, (5, -3, 0))]
        bodies = [
            # Capsule lying along +X (Z rotation of -90 deg turns its +Y axis to +X), cylinder height 4.
            make_body(0, 0, 2, (0.5, 4.0, 0), (2, 0, 0), (0, 0, -math.pi / 2)),
            # Box with half extents (0.25, 0.25, 3): capsule along Z, radius 0.25.
            make_body(0, 0, 1, (0.25, 0.25, 3.0), (0, 1, 0)),
            make_body(1, 1, 0, (0.3, 0, 0), (5, -1, 0), group=1),
        ]
        extension = self.build(bones, bodies)
        capsule = extension["colliders"][0]["shape"]["capsule"]
        self.assertTrue(close(capsule["offset"], [0.0, 0.0, 0.0]))
        self.assertTrue(close(capsule["tail"], [0.32, 0.0, 0.0]))
        self.assertAlmostEqual(capsule["radius"], 0.04)
        box = extension["colliders"][1]["shape"]["capsule"]
        # Z is mirrored: the PMX -Z end becomes the glTF +Z end.
        self.assertTrue(close(box["offset"], [0.0, 0.08, 0.22]))
        self.assertTrue(close(box["tail"], [0.0, 0.08, -0.22]))
        self.assertAlmostEqual(box["radius"], 0.02)

    def test_locked_and_free_joint_limits(self):
        bones = [make_bone("a", -1, (0, 0, 0)), make_bone("b", 0, (0, -1, 0)), make_bone("c", 1, (0, -2, 0))]
        bodies = [make_body(0, 0), make_body(0, 1, group=1), make_body(1, 2, group=1)]
        locked = types.SimpleNamespace(
            rigid_a=0, rigid_b=1, rotation_min=(0, 0, 0), rotation_max=(0, 0, 0), spring_rotation=(500, 500, 500)
        )
        free = types.SimpleNamespace(
            rigid_a=1, rigid_b=2, rotation_min=(-4, 0, 0), rotation_max=(4, 0, 0), spring_rotation=(0, 0, 0)
        )
        extension = self.build(bones, bodies, [locked, free])
        joints = extension["springs"][0]["joints"]
        # A joint with no rotation range flexes a little like Bullet's soft constraint: small cone, no gravity.
        self.assertAlmostEqual(joints[0]["extras"]["plana"]["maxAngle"], math.radians(6.0), places=5)
        self.assertAlmostEqual(joints[0]["stiffness"], 1.0)
        self.assertEqual(joints[0]["gravityPower"], 0.0)
        self.assertNotIn("extras", joints[1])
        self.assertAlmostEqual(joints[1]["gravityPower"], 0.25)
        # Welded on request: it swings with the joint above it instead.
        model = types.SimpleNamespace(bones=bones, rigid_bodies=bodies, joints=[locked, free])
        welded = convert_pmx_to_gltf.build_spring_extension(model, [1, 2, 3], ["a", "b", "c"], rigid_locked_joints=True)
        self.assertEqual(welded["springs"][0]["joints"][0]["extras"]["plana"], {"rigid": True})
        self.assertAlmostEqual(welded["springs"][0]["joints"][0]["stiffness"], 4.0)

    def test_locked_chain_bodies_collide_with_other_chains(self):
        # Hips, a coat flap locked by zero-range joints (group 4) and a free skirt strand (group 2) under it.
        bones = [
            make_bone("下半身", -1, (0, 10, 0)),
            make_bone("コート", 0, (0, 9, 2)),
            make_bone("コート先", 1, (0, 5, 2)),
            make_bone("スカート", 0, (0, 9, 1)),
            make_bone("スカート先", 3, (0, 6, 1)),
        ]
        bodies = [
            make_body(0, 0, 0, (1.0, 0, 0), (0, 10, 0), group=0),
            make_body(1, 1, 2, (0.3, 3.0, 0), (0, 7, 2), group=4, mask=0xFFEF),
            make_body(3, 1, 2, (0.2, 2.0, 0), (0, 7.5, 1), group=2, mask=0xFFFB),
        ]
        locked = types.SimpleNamespace(
            rigid_a=0, rigid_b=1, rotation_min=(0, 0, 0), rotation_max=(0, 0, 0), spring_rotation=(0, 0, 0)
        )
        free = types.SimpleNamespace(
            rigid_a=0, rigid_b=2, rotation_min=(-1, 0, 0), rotation_max=(1, 0, 0), spring_rotation=(0, 0, 0)
        )
        extension = self.build(bones, bodies, [locked, free])
        self.assertEqual([group["name"] for group in extension["colliderGroups"]], ["mmd_group_0", "mmd_group_4"])
        self.assertEqual(extension["colliders"][1]["node"], 2)  # the coat body, on its own bone
        coat, skirt = extension["springs"]
        self.assertEqual(coat["colliderGroups"], [0])  # the coat's mask leaves out its own group
        self.assertEqual(skirt["colliderGroups"], [0, 1])  # the skirt is held under the coat

    def test_models_without_dynamic_bodies_use_bone_name_prefixes(self):
        bones = [
            make_bone("頭", -1, (0, 10, 0)),
            make_bone("Ext_Hair1", 0, (0, 9, 1)),
            make_bone("Ext_Hair2", 1, (0, 8, 1)),
        ]
        extension = self.build(bones, [make_body(0, 0)])
        self.assertEqual(len(extension["springs"]), 1)
        self.assertEqual([joint["node"] for joint in extension["springs"][0]["joints"]], [2, 3])
        self.assertIsNone(self.build(bones[:1], []))


def read_png(data):
    """Minimal PNG reader for the converter's own output (8-bit RGB / RGBA, filter 0 rows)."""
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    offset, idat, header = 8, b"", None
    while offset < len(data):
        length, kind = struct.unpack_from(">I4s", data, offset)
        payload = data[offset + 8 : offset + 8 + length]
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", payload)
        elif kind == b"IDAT":
            idat += payload
        offset += 12 + length
    width, height, _, color_type, _, _, _ = header
    channels = 4 if color_type == 6 else 3
    raw = zlib.decompress(idat)
    stride = width * channels + 1
    rows = [raw[y * stride + 1 : (y + 1) * stride] for y in range(height)]
    pixels = [[tuple(row[x * channels : (x + 1) * channels]) for x in range(width)] for row in rows]
    return width, height, channels, pixels


def make_bmp(width, height, bpp, rows_bottom_up, palette=None, top_down=False):
    stride = ((width * bpp + 31) // 32) * 4
    pixels = b"".join(row + b"\0" * (stride - len(row)) for row in rows_bottom_up)
    palette_bytes = b"".join(bytes((b, g, r, 0)) for (r, g, b) in (palette or []))
    offset = 14 + 40 + len(palette_bytes)
    header = struct.pack(
        "<IiiHHIIiiII", 40, width, -height if top_down else height, 1, bpp, 0, len(pixels), 0, 0, len(palette or []), 0
    )
    return b"BM" + struct.pack("<IHHI", offset + len(pixels), 0, 0, offset) + header + palette_bytes + pixels


def make_tga(image_type, width, height, bpp, payload, descriptor=0):
    return struct.pack("<BBBHHBHHHHBB", 0, 0, image_type, 0, 0, 0, 0, 0, width, height, bpp, descriptor) + payload


class BmpTgaToPngTest(unittest.TestCase):
    RED, GREEN, BLUE, WHITE = (255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255)

    def roundtrip(self, data, suffix):
        with tempfile.TemporaryDirectory() as directory:
            source = os.path.join(directory, "image" + suffix)
            target = os.path.join(directory, "image.png")
            with open(source, "wb") as handle:
                handle.write(data)
            has_alpha = bmp_tga_to_png.convert_file(source, target)
            with open(target, "rb") as handle:
                width, height, channels, pixels = read_png(handle.read())
        self.assertEqual(has_alpha, channels == 4)
        return width, height, channels, pixels

    def test_bmp_24_bit_bottom_up(self):
        # Bottom row first in the file: blue, white; top row: red, green.
        data = make_bmp(2, 2, 24, [bytes((255, 0, 0, 255, 255, 255)), bytes((0, 0, 255, 0, 255, 0))])
        _, _, channels, pixels = self.roundtrip(data, ".bmp")
        self.assertEqual(channels, 3)
        self.assertEqual(pixels, [[self.RED, self.GREEN], [self.BLUE, self.WHITE]])

    def test_bmp_32_bit_zero_alpha_is_opaque(self):
        data = make_bmp(1, 1, 32, [bytes((0, 0, 255, 0))])
        _, _, channels, pixels = self.roundtrip(data, ".bmp")
        self.assertEqual((channels, pixels), (3, [[self.RED]]))

    def test_bmp_8_bit_palette_top_down(self):
        data = make_bmp(3, 1, 8, [bytes((2, 0, 1))], palette=[self.RED, self.GREEN, self.BLUE], top_down=True)
        _, _, _, pixels = self.roundtrip(data, ".bmp")
        self.assertEqual(pixels, [[self.BLUE, self.RED, self.GREEN]])

    def test_tga_32_bit_keeps_alpha(self):
        # Origin bottom-left (descriptor 8 alpha bits): first row in the file is the bottom row.
        payload = bytes((0, 0, 255, 128, 0, 255, 0, 255))  # bottom: half-transparent red; top: green
        width, height, channels, pixels = self.roundtrip(make_tga(2, 1, 2, 32, payload, descriptor=8), ".tga")
        self.assertEqual((width, height, channels), (1, 2, 4))
        self.assertEqual(pixels, [[(0, 255, 0, 255)], [(255, 0, 0, 128)]])

    def test_tga_rle_24_bit_top_down(self):
        payload = bytes((0x82, 255, 0, 0)) + bytes((0x00, 0, 0, 255))  # 3 x blue (run), then 1 x red (raw)
        _, _, channels, pixels = self.roundtrip(make_tga(10, 2, 2, 24, payload, descriptor=0x20), ".tga")
        self.assertEqual(channels, 3)
        self.assertEqual(pixels, [[self.BLUE, self.BLUE], [self.BLUE, self.RED]])

    def test_tga_grayscale_and_misnamed_bmp(self):
        _, _, _, pixels = self.roundtrip(make_tga(3, 2, 1, 8, bytes((0, 200))), ".tga")
        self.assertEqual(pixels, [[(0, 0, 0), (200, 200, 200)]])
        # A BMP saved under a .tga name is sniffed by its header.
        data = make_bmp(1, 1, 24, [bytes((0, 255, 0))])
        _, _, _, pixels = self.roundtrip(data, ".tga")
        self.assertEqual(pixels, [[self.GREEN]])

    def test_unsupported_input_raises(self):
        with self.assertRaises(ValueError):
            bmp_tga_to_png.decode_tga(make_tga(32, 1, 1, 24, b"\0\0\0"))


class SourceConventionTest(unittest.TestCase):
    """The MMD mirror here must give the same answers as the cooker's SourceConventions.h
    (tests/cooker/TestSourceConventions.cpp uses the same numbers; AGENTS.md rule `source-conventions`)."""

    def test_positions_scale_to_meters_and_mirror_z(self):
        for got, want in zip(convert_pmx_to_gltf.to_gltf_vector((1.0, 2.0, 3.0)), (0.08, 0.16, -0.24), strict=True):
            self.assertAlmostEqual(got, want, places=6)

    def test_model_front_moves_to_positive_z(self):
        nose = convert_pmx_to_gltf.to_gltf_vector((0.0, 20.0, -1.0))
        self.assertGreater(nose[2], 0.0)

    def test_rotations_negate_x_and_y(self):
        half = math.pi / 8.0
        mmd_45_about_y = (0.0, math.sin(half), 0.0, math.cos(half))
        engine = convert_pmx_to_gltf.mirror_quaternion(mmd_45_about_y)
        self.assertAlmostEqual(engine[1], -math.sin(half))
        self.assertAlmostEqual(engine[3], math.cos(half))
        self.assertEqual(convert_pmx_to_gltf.mirror_euler((0.1, 0.2, 0.3)), (-0.1, -0.2, 0.3))


if __name__ == "__main__":
    unittest.main(verbosity=2)
