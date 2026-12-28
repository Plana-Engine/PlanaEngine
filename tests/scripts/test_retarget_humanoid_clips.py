#!/usr/bin/env python3
"""Test for scripts/content/retarget_humanoid_clips.py.

1. Self retarget: a clip that generate_mpfb2_human.py builds on the mannequin's skeleton must give back the builder's
   pose (same humanoid rotations), so the T-pose calibration matches the builder's exactly.
2. A synthetic BVH (centimetres, T-pose, Euler ZYX channels, walking along +X with its left side on -Z) must map
   every humanoid bone, keep its straight neck straight on the mannequin's forward-leaning neck, turn to face +Z,
   cut a one-cycle loop, stay in place, loop exactly, and keep the thigh swing angle about the character's left
   axis. Standard library only.
"""

import math
import pathlib
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "content"))
import generate_mpfb2_human as builder  # noqa: E402
import retarget_humanoid_clips as retarget  # noqa: E402

MANNEQUIN_GLB = REPO_ROOT / "engine/content" / "models" / "mpfb2_human" / "mpfb2_human.glb"

SKELETON = [
    ("Hips", None, (0.0, 90.0, 0.0)),
    ("Chest", "Hips", (0.0, 10.0, 0.0)),
    ("Chest2", "Chest", (0.0, 15.0, 0.0)),
    ("Neck", "Chest2", (0.0, 20.0, 0.0)),
    ("Head", "Neck", (0.0, 10.0, 0.0)),
    ("LeftCollar", "Chest2", (0.0, 15.0, -4.0)),
    ("LeftShoulder", "LeftCollar", (0.0, 0.0, -14.0)),
    ("LeftElbow", "LeftShoulder", (0.0, 0.0, -28.0)),
    ("LeftWrist", "LeftElbow", (0.0, 0.0, -25.0)),
    ("RightCollar", "Chest2", (0.0, 15.0, 4.0)),
    ("RightShoulder", "RightCollar", (0.0, 0.0, 14.0)),
    ("RightElbow", "RightShoulder", (0.0, 0.0, 28.0)),
    ("RightWrist", "RightElbow", (0.0, 0.0, 25.0)),
    ("LeftHip", "Hips", (0.0, -5.0, -9.0)),
    ("LeftKnee", "LeftHip", (0.0, -40.0, 0.0)),
    ("LeftAnkle", "LeftKnee", (0.0, -37.0, 0.0)),
    ("LeftToe", "LeftAnkle", (12.0, -6.0, 0.0)),
    ("RightHip", "Hips", (0.0, -5.0, 9.0)),
    ("RightKnee", "RightHip", (0.0, -40.0, 0.0)),
    ("RightAnkle", "RightKnee", (0.0, -37.0, 0.0)),
    ("RightToe", "RightAnkle", (12.0, -6.0, 0.0)),
]
FPS = 60
DURATION_SEC = 3.0
CYCLE_SEC = 1.0
SPEED_CMPS = 120.0
SWING_RAD = 0.5


def thigh_angle(time_sec: float) -> float:
    return SWING_RAD * math.sin(2.0 * math.pi * time_sec / CYCLE_SEC)


def write_bvh(path: pathlib.Path, skeleton: list = SKELETON) -> None:
    lines = ["HIERARCHY"]
    children = {name: [c for c, p, _ in skeleton if p == name] for name, _, _ in skeleton}

    def emit(name: str, depth: int) -> None:
        pad = "  " * depth
        offset = next(o for n, _, o in skeleton if n == name)
        lines.append(f"{pad}{'ROOT' if depth == 0 else 'JOINT'} {name}")
        lines.append(pad + "{")
        lines.append(f"{pad}  OFFSET {offset[0]} {offset[1]} {offset[2]}")
        if depth == 0:
            lines.append(f"{pad}  CHANNELS 6 Xposition Yposition Zposition Zrotation Yrotation Xrotation")
        else:
            lines.append(f"{pad}  CHANNELS 3 Zrotation Yrotation Xrotation")
        if children[name]:
            for child in children[name]:
                emit(child, depth + 1)
        else:
            lines.append(f"{pad}  End Site")
            lines.append(pad + "  {")
            lines.append(f"{pad}    OFFSET 0.0 1.0 0.0")
            lines.append(pad + "  }")
        lines.append(pad + "}")

    emit("Hips", 0)
    frame_count = int(DURATION_SEC * FPS) + 1
    lines += ["MOTION", f"Frames: {frame_count}", f"Frame Time: {1.0 / FPS}"]
    for frame in range(frame_count):
        time_sec = frame / FPS
        values = []
        for name, _, _ in skeleton:
            if name == "Hips":
                values += [SPEED_CMPS * time_sec, 90.0 + 2.0 * math.cos(4.0 * math.pi * time_sec), 0.0, 0.0, 0.0, 0.0]
            elif name == "LeftHip":
                values += [-math.degrees(thigh_angle(time_sec)), 0.0, 0.0]
            elif name == "RightHip":
                values += [math.degrees(thigh_angle(time_sec)), 0.0, 0.0]
            else:
                values += [0.0, 0.0, 0.0]
        lines.append(" ".join(f"{v:.6f}" for v in values))
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def pose_rise(phase: float) -> builder.Pose:
    """From lying face down to standing, with other angles on the left than on the right."""
    remaining = 1.0 - builder.smoothstep(phase)
    bend = math.sin(phase * math.pi)
    rotations = builder.relaxed_arms(-0.9 * remaining, -0.9 * remaining, 1.1 * remaining + 0.2)
    turns = {
        "hips": 1.45 * remaining,
        "spine": 0.35 * bend,
        "leftUpperLeg": -0.8 * bend,
        "rightUpperLeg": -0.5 * bend,
        "leftLowerLeg": 1.1 * bend,
        "rightLowerLeg": 0.8 * bend,
    }
    rotations |= {bone: builder.quat_euler_xyz(angle, 0.0, 0.0) for bone, angle in turns.items()}
    return [0.0, 0.18 * remaining + builder.STANDING_HIPS_HEIGHT * (1.0 - remaining), 0.0], rotations


def read_built_take() -> retarget.Take:
    """The clip of pose_rise, built on the mannequin's skeleton and read back."""
    rest = retarget.read_glb_take(MANNEQUIN_GLB, "RollRootMotion", 20.0)
    skeleton = builder.Skeleton(
        rest.names,
        rest.parents,
        *rest.world(rest.rest_translation, rest.rest_rotation),
        {name: bone for bone, name in enumerate(rest.names)},
        rest.rest_translation,
        rest.rest_rotation,
    )
    buffer = builder.GlbBuffer()
    clips = builder.ClipBuilder(skeleton, builder.t_pose_world_rotations(skeleton), {}, buffer)
    animation = clips.build("Rise", 0.7, [pose_rise(sample / 14) for sample in range(15)])
    document = {
        "asset": {"version": "2.0"},
        "nodes": builder.skeleton_nodes(skeleton),
        "skins": [{"skeleton": 0, "joints": list(range(len(rest.names)))}],
        "animations": [animation],
        "buffers": [{"byteLength": len(buffer.data)}],
        "bufferViews": buffer.views,
        "accessors": buffer.accessors,
    }
    with tempfile.TemporaryDirectory() as folder:
        path = pathlib.Path(folder) / "rise.glb"
        builder.write_glb(path, document, buffer.data)
        return retarget.read_glb_take(path, "Rise", 20.0)


class RetargetTest(unittest.TestCase):
    def setUp(self) -> None:
        self.mannequin = retarget.Mannequin(MANNEQUIN_GLB)

    def test_self_retarget_matches_builder(self) -> None:
        take = read_built_take()
        motion = retarget.retarget(take, self.mannequin)
        clip = retarget.build_clip(
            motion,
            {"name": "t", "source_label": "t", "license": "t", "loop": False, "find_loop": False},
            self.mannequin,
        )
        frame = clip["frames"][7]
        left_thigh = retarget.q_log(frame["rotations"]["leftUpperLeg"])
        self.assertAlmostEqual(left_thigh[0], -0.8, places=3)
        right_thigh = retarget.q_log(frame["rotations"]["rightUpperLeg"])
        self.assertAlmostEqual(right_thigh[0], -0.5, places=3)
        left_knee = retarget.q_log(frame["rotations"]["leftLowerLeg"])
        self.assertAlmostEqual(left_knee[0], 1.1, places=3)
        left_foot = retarget.q_log(frame["rotations"]["leftFoot"])
        self.assertLess(sum(abs(c) for c in left_foot), 2e-3)

    def test_standing_knees_face_the_feet(self) -> None:
        pose = {bone: retarget.q_identity() for bone in retarget.HUMANOID_ORDER}
        pose["rightUpperLeg"] = retarget.q_axis_angle([0.0, 0.0, 1.0], 0.05)
        pose["rightLowerLeg"] = retarget.q_axis_angle([0.0, 0.0, 1.0], -0.1)
        locals_ = [{bone: list(q) for bone, q in pose.items()} for _ in range(31)]
        hips = [[0.0, self.mannequin.pelvis_height_m - 0.01, 0.0] for _ in locals_]
        retarget.relax_stance(hips, locals_, self.mannequin, 30.0)
        for side in ("left", "right"):
            for frame in range(len(locals_)):
                _, thigh, shin, _, (_, shin_world, foot_world) = retarget.leg_segments(
                    hips[frame], locals_[frame], self.mannequin, side
                )
                foot_yaw = retarget.q_yaw_of(foot_world)
                self.assertAlmostEqual(retarget.q_yaw_of(shin_world), foot_yaw, delta=math.radians(3.0))
                self.assertAlmostEqual(retarget.q_rotate(foot_world, [0.0, 1.0, 0.0])[1], 1.0, places=4)
                ankle = retarget.v_normalize(retarget.v_add(thigh, shin))
                knee = retarget.v_sub(thigh, retarget.v_scale(ankle, retarget.v_dot(thigh, ankle)))
                toes = [math.sin(foot_yaw), 0.0, math.cos(foot_yaw)]
                self.assertGreater(retarget.v_dot(retarget.v_normalize(knee), toes), 0.95)

    def test_standing_palms_face_the_thighs(self) -> None:
        pose = {bone: retarget.q_identity() for bone in retarget.HUMANOID_ORDER}
        z_axis, x_axis = [0.0, 0.0, 1.0], [1.0, 0.0, 0.0]
        pose["leftUpperArm"] = retarget.q_axis_angle(z_axis, -math.radians(80.0))
        pose["rightUpperArm"] = retarget.q_axis_angle(z_axis, math.radians(80.0))
        pose["leftLowerArm"] = retarget.q_axis_angle(x_axis, 0.3)
        pose["rightLowerArm"] = retarget.q_axis_angle(x_axis, 0.8)
        locals_ = [{bone: list(q) for bone, q in pose.items()} for _ in range(31)]
        hips = [[0.0, self.mannequin.pelvis_height_m - 0.01, 0.0] for _ in locals_]
        retarget.relax_stance(hips, locals_, self.mannequin, 30.0)
        for frame in locals_:
            backs = []
            for side, lateral in (("left", 1.0), ("right", -1.0)):
                hand = retarget.q_identity()
                for bone in ("hips", "spine", "chest", "upperChest", "Shoulder", "UpperArm", "LowerArm", "Hand"):
                    hand = retarget.q_multiply(hand, frame[bone if bone[0].islower() else f"{side}{bone}"])
                across = retarget.q_rotate(hand, [0.0, 0.0, -1.0])
                backs.append(math.degrees(math.atan2(lateral * across[0], -across[2])))
            for back in backs:
                self.assertAlmostEqual(back, 15.0, delta=5.0)
            self.assertAlmostEqual(backs[0], backs[1], delta=2.0)

    def test_soles_stand_level_on_the_ground(self) -> None:
        motion = retarget.HumanoidMotion()
        motion.fps = 30.0
        toes_up = retarget.q_axis_angle([1.0, 0.0, 0.0], -0.2)
        for frame in range(60):
            pose = {bone: retarget.q_identity() for bone in retarget.HUMANOID_ORDER}
            for bone in ("leftFoot", "leftToes", "rightFoot", "rightToes"):
                pose[bone] = list(toes_up)
            if frame >= 30:
                pose["leftUpperLeg"] = retarget.q_axis_angle([1.0, 0.0, 0.0], -0.05 * min(frame - 30, 10))
            motion.deltas.append(pose)
            motion.hips.append([0.0, self.mannequin.pelvis_height_m + 0.08, 0.0])
        retarget.stand_on_ground(motion, self.mannequin)
        for hips, deltas in zip(motion.hips, motion.deltas, strict=True):
            ankle, foot = retarget.posed_foot(hips, deltas, self.mannequin, "right")
            self.assertAlmostEqual(ankle[1], self.mannequin.ankle_height_m, delta=0.005)
            self.assertAlmostEqual(ankle[1] + foot[1], self.mannequin.ball_height_m["right"], delta=0.005)

    def test_mirror(self) -> None:
        take = read_built_take()
        motion = retarget.retarget(take, self.mannequin)
        clip = retarget.build_clip(
            motion,
            {"name": "t", "source_label": "t", "license": "t", "loop": False, "find_loop": False},
            self.mannequin,
        )
        clip["velocity_mps"] = [0.25, 1.0]
        mirrored = retarget.mirror_clip(clip)
        self.assertEqual(mirrored["name"], "tMirror")
        self.assertEqual(mirrored["velocity_mps"], [-0.25, 1.0])
        frame = clip["frames"][7]
        mirrored_frame = mirrored["frames"][7]
        self.assertEqual(mirrored_frame["hips"][0], -frame["hips"][0] + 0.0)
        self.assertEqual(mirrored_frame["hips"][1:], frame["hips"][1:])
        right_thigh = retarget.q_log(mirrored_frame["rotations"]["rightUpperLeg"])
        self.assertAlmostEqual(right_thigh[0], -0.8, places=3)
        left_thigh = retarget.q_log(mirrored_frame["rotations"]["leftUpperLeg"])
        self.assertAlmostEqual(left_thigh[0], -0.5, places=3)
        turn = retarget.q_axis_angle([0.0, 1.0, 0.0], 0.3)
        clip["frames"][0]["rotations"]["hips"] = turn
        hips = retarget.q_log(retarget.mirror_clip(clip)["frames"][0]["rotations"]["hips"])
        self.assertAlmostEqual(hips[1], -0.3, places=4)
        twice = retarget.mirror_clip(retarget.mirror_clip(clip))
        for original, back in zip(clip["frames"], twice["frames"], strict=True):
            self.assertEqual(original["hips"], back["hips"])
            for bone in retarget.HUMANOID_ORDER:
                for a, b in zip(original["rotations"][bone], back["rotations"][bone], strict=True):
                    self.assertAlmostEqual(a, b, places=5)

    def test_bvh_walk(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            path = pathlib.Path(folder) / "walk.bvh"
            write_bvh(path)
            take = retarget.read_bvh(path, 60.0)
        rest_positions, _ = take.world(take.rest_translation, take.rest_rotation)
        mapping = retarget.map_humanoid(take, rest_positions)
        self.assertEqual(take.names[mapping["leftUpperLeg"]], "LeftHip")
        self.assertEqual(take.names[mapping["rightUpperArm"]], "RightShoulder")
        self.assertEqual(take.names[mapping["leftToes"]], "LeftToe")
        self.assertEqual(take.names[mapping["upperChest"]], "Chest2")

        motion = retarget.retarget(take, self.mannequin)
        mannequin_neck = retarget.v_normalize(self.mannequin.segment_offset[("neck", "head")])
        self.assertGreater(retarget.v_dot(mannequin_neck, [0.0, 0.0, 1.0]), 0.05)
        neck = retarget.q_rotate(motion.deltas[0]["neck"], mannequin_neck)
        self.assertGreater(neck[1], 0.999)
        clip_source = {"name": "Walk", "source_label": "t", "license": "t", "min_loop_sec": 0.7, "max_loop_sec": 1.6}
        clip = retarget.build_clip(motion, clip_source, self.mannequin)
        frames = clip["frames"]
        self.assertAlmostEqual((len(frames) - 1) / FPS, CYCLE_SEC, delta=1.5 / FPS)

        scale = self.mannequin.leg_length_m / 0.82
        self.assertAlmostEqual(clip["speed_mps"], 1.2 * scale, delta=0.02)
        self.assertGreater(clip["velocity_mps"][1], 0.0)
        self.assertLess(abs(clip["velocity_mps"][0]), 0.02)

        self.assertEqual(frames[0]["hips"], frames[-1]["hips"])
        self.assertAlmostEqual(frames[0]["hips"][0], 0.0, places=4)
        for bone in ("leftUpperLeg", "rightUpperLeg", "hips"):
            self.assertLess(retarget.q_angle_between(frames[0]["rotations"][bone], frames[-1]["rotations"][bone]), 1e-3)
        largest = max(abs(retarget.q_log(f["rotations"]["leftUpperLeg"])[0]) for f in frames)
        self.assertAlmostEqual(largest, SWING_RAD, delta=0.01)
        for f in frames:
            axis = retarget.q_log(f["rotations"]["leftUpperLeg"])
            self.assertLess(abs(axis[1]) + abs(axis[2]), 1e-3)
        mean_height = sum(f["hips"][1] for f in frames) / len(frames)
        self.assertAlmostEqual(mean_height, retarget.STANDING_HIPS_NORMALIZED, delta=0.06)

    def test_two_neck_joints_map_the_named_head(self) -> None:
        skeleton = [joint for joint in SKELETON if joint[0] != "Head"] + [
            ("Neck2", "Neck", (0.0, 5.0, 0.0)),
            ("Head", "Neck2", (0.0, 6.0, 0.0)),
            ("HeadTop", "Head", (0.0, 15.0, 0.0)),
        ]
        with tempfile.TemporaryDirectory() as folder:
            path = pathlib.Path(folder) / "walk.bvh"
            write_bvh(path, skeleton)
            take = retarget.read_bvh(path, 60.0)
        rest_positions, _ = take.world(take.rest_translation, take.rest_rotation)
        mapping = retarget.map_humanoid(take, rest_positions)
        self.assertEqual(take.names[mapping["neck"]], "Neck")
        self.assertEqual(take.names[mapping["head"]], "Head")

    def test_cmu_bvh_hip_helpers_are_not_the_thighs(self) -> None:
        # The CMU BVH conversions put an LHipJoint/RHipJoint at the hips' own position above each thigh.
        skeleton = []
        for name, parent, offset in SKELETON:
            if name in ("LeftHip", "RightHip"):
                helper = "LHipJoint" if name == "LeftHip" else "RHipJoint"
                skeleton.append((helper, "Hips", (0.0, 0.0, 0.0)))
                parent = helper
            skeleton.append((name, parent, offset))
        with tempfile.TemporaryDirectory() as folder:
            path = pathlib.Path(folder) / "walk.bvh"
            write_bvh(path, skeleton)
            take = retarget.read_bvh(path, 60.0)
        rest_positions, _ = take.world(take.rest_translation, take.rest_rotation)
        mapping = retarget.map_humanoid(take, rest_positions)
        self.assertEqual(take.names[mapping["hips"]], "Hips")
        self.assertEqual(take.names[mapping["leftUpperLeg"]], "LeftHip")
        self.assertEqual(take.names[mapping["rightFoot"]], "RightAnkle")
        self.assertEqual(retarget.side_of("LHipJoint"), "left")
        self.assertEqual(retarget.side_of("RThumb"), "right")
        self.assertEqual(retarget.side_of("LowerBack"), "")

    def test_match_torso_lean_keeps_the_head_over_the_hips(self) -> None:
        skeleton = [
            (name, "Chest3" if parent == "Chest2" else parent, offset)
            for name, parent, offset in SKELETON
            if name not in ("Neck", "Head")
        ] + [
            ("Chest3", "Chest2", (0.0, 6.0, 0.0)),
            ("Neck", "Chest3", (-3.0, 10.0, 0.0)),  # back is -X: the take walks along +X
            ("Head", "Neck", (0.0, 12.0, 0.0)),
        ]
        with tempfile.TemporaryDirectory() as folder:
            path = pathlib.Path(folder) / "walk.bvh"
            write_bvh(path, skeleton)
            take = retarget.read_bvh(path, 60.0)
        rest_positions, _ = take.world(take.rest_translation, take.rest_rotation)
        mapping = retarget.map_humanoid(take, rest_positions)
        self.assertEqual(take.names[mapping["upperChest"]], "Chest3")
        chord = retarget.v_sub(rest_positions[mapping["head"]], rest_positions[mapping["hips"]])
        source = retarget.v_normalize([-chord[2], chord[1], chord[0]])

        def lean_off_source_deg(motion: retarget.HumanoidMotion) -> float:
            mannequin = retarget.v_normalize(retarget.torso_chord(motion.deltas[0], self.mannequin))
            return math.degrees(math.acos(min(1.0, retarget.v_dot(mannequin, source))))

        plain = retarget.retarget(take, self.mannequin)
        matched = retarget.retarget(take, self.mannequin, match_lean=True)
        self.assertGreater(lean_off_source_deg(plain), 5.0)
        self.assertLess(lean_off_source_deg(matched), 0.5)
        for bone in ("hips", "leftUpperLeg", "rightLowerLeg", "leftFoot"):
            for a, b in zip(plain.deltas[30][bone], matched.deltas[30][bone], strict=True):
                self.assertAlmostEqual(a, b, places=6)

    def test_straight_neck_keeps_a_level_head_level(self) -> None:
        skeleton = [(name, parent, (0.0, 12.0, 0.0) if name == "Head" else offset) for name, parent, offset in SKELETON]
        with tempfile.TemporaryDirectory() as folder:
            path = pathlib.Path(folder) / "walk.bvh"
            write_bvh(path, skeleton)
            take = retarget.read_bvh(path, 60.0)

        def looks_up_deg(*, straight_neck: bool) -> float:
            motion = retarget.retarget(take, self.mannequin, straight_neck=straight_neck)
            return math.degrees(math.asin(retarget.q_rotate(motion.deltas[0]["head"], [0.0, 0.0, 1.0])[1]))

        self.assertGreater(looks_up_deg(straight_neck=False), 10.0)
        self.assertAlmostEqual(looks_up_deg(straight_neck=True), 0.0, places=3)

        bent, straight = (retarget.retarget(take, self.mannequin, straight_neck=flag) for flag in (False, True))
        self.assertGreater(retarget.neck_bent_back_deg(bent), retarget.MAX_NECK_BENT_BACK_DEG)
        self.assertLess(retarget.neck_bent_back_deg(straight), retarget.MAX_NECK_BENT_BACK_DEG)

    def test_smooth_arms_and_head_calms_a_flicker_and_keeps_the_swing(self) -> None:
        motion = retarget.HumanoidMotion()
        swing_rad, flicker_rad = 0.4, 0.1
        for frame in range(90):
            swing = swing_rad * math.sin(2.0 * math.pi * frame / 30.0)
            flicker = flicker_rad * (1.0 if frame % 2 else -1.0)
            deltas = {bone: retarget.q_identity() for bone in retarget.HUMANOID_ORDER}
            deltas["leftLowerArm"] = retarget.q_axis_angle([1.0, 0.0, 0.0], swing + flicker)
            deltas["leftHand"] = deltas["leftLowerArm"]
            deltas["leftUpperLeg"] = retarget.q_axis_angle([1.0, 0.0, 0.0], flicker)
            motion.deltas.append(deltas)
        retarget.smooth_arms_and_head(motion, 4.0)

        def angle_x(rotation: retarget.Quat) -> float:
            return retarget.q_log(rotation)[0]

        arm = [angle_x(deltas["leftLowerArm"]) for deltas in motion.deltas]
        steps = [abs(b - a) for a, b in zip(arm[30:60], arm[31:61], strict=True)]
        self.assertLess(max(steps), 0.1)
        self.assertGreater(max(arm[30:60]), 0.8 * swing_rad)
        for deltas in motion.deltas:
            for a, b in zip(deltas["leftHand"], deltas["leftLowerArm"], strict=True):
                self.assertAlmostEqual(a, b, places=6)
        self.assertAlmostEqual(angle_x(motion.deltas[31]["leftUpperLeg"]), flicker_rad, places=6)

    def test_hips_offset_lowers_the_take(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            path = pathlib.Path(folder) / "walk.bvh"
            write_bvh(path)
            take = retarget.read_bvh(path, 60.0)
        motion = retarget.retarget(take, self.mannequin)
        clip_source = {"name": "Walk", "source_label": "t", "license": "t", "min_loop_sec": 0.7, "max_loop_sec": 1.6}
        plain = retarget.build_clip(motion, dict(clip_source), self.mannequin)["frames"]
        lowered = retarget.build_clip(motion, dict(clip_source, hips_offset_m=-0.02), self.mannequin)["frames"]
        self.assertEqual(len(plain), len(lowered))
        drop = 0.02 * retarget.STANDING_HIPS_NORMALIZED / self.mannequin.pelvis_height_m
        for a, b in zip(plain, lowered, strict=True):
            self.assertAlmostEqual(b["hips"][1], a["hips"][1] - drop, places=4)


if __name__ == "__main__":
    unittest.main(verbosity=2)
