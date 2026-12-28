#!/usr/bin/env python3
"""Builds the standard humanoid animation skeleton GLB (`engine/content/models/mpfb2_human/mpfb2_human.glb`) from
official CC0 MPFB2 (MakeHuman for Blender) data. The GLB holds a skeleton, a skin and animation clips, and no
meshes: the mannequin you see is `ual_mannequin`, which plays these clips through humanoid retargeting.
  - Joint positions: mpfb2/src/mpfb/data/3dobjs/base.obj joint cubes (CC0 1.0 Universal), shaped by the
                     macro targets universal-male-young-averagemuscle-averageweight + asian/caucasian blend
  - Skeleton rig:    mpfb2/src/mpfb/data/rigs/standard/rig.game_engine.json (53 bones: Root, pelvis,
                     spine_01..03, neck_01, head, clavicle_l/r, upperarm_l/r, lowerarm_l/r, hand_l/r,
                     thigh_l/r, calf_l/r, foot_l/r, ball_l/r, thumb_01_l..pinky_03_r)
  - Animations:      every clip in mpfb2_human_clips/*.json.gz (motion capture and authored clips, see
                     scripts/content/retarget_humanoid_clips.py) plus 5 procedural clips (WaveUpperBody,
                     HitAdditive, RollRootMotion, GetUpFront, GetUpBack)
"""

import dataclasses
import gzip
import itertools
import json
import math
import pathlib
import struct
import sys
import urllib.request

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from no_arguments import refuse_arguments  # noqa: E402

MPFB_RAW_BASE = "https://raw.githubusercontent.com/makehumancommunity/mpfb2/master/src/mpfb/data"

REQUIRED_FILES = {
    "base.obj": f"{MPFB_RAW_BASE}/3dobjs/base.obj",
    "rig.game_engine.json": f"{MPFB_RAW_BASE}/rigs/standard/rig.game_engine.json",
    "male_avg.target.gz": (
        f"{MPFB_RAW_BASE}/targets/macrodetails/universal-male-young-averagemuscle-averageweight.target.gz"
    ),
    "cauc_male.target.gz": f"{MPFB_RAW_BASE}/targets/macrodetails/caucasian-male-young.target.gz",
    "asian_male.target.gz": f"{MPFB_RAW_BASE}/targets/macrodetails/asian-male-young.target.gz",
}


def ensure_raw_files(cache_directory: pathlib.Path) -> None:
    cache_directory.mkdir(parents=True, exist_ok=True)
    for filename, url in REQUIRED_FILES.items():
        destination = cache_directory / filename
        if not destination.exists():
            print(f"[mpfb2] Downloading {filename}...")
            urllib.request.urlretrieve(url, destination)


def load_target_gz(path: pathlib.Path, scale: float = 1.0) -> dict[int, tuple[float, float, float]]:
    deltas: dict[int, tuple[float, float, float]] = {}
    with gzip.open(path, "rt", encoding="utf-8") as f:
        for raw in f:
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split()
            if len(parts) >= 4:
                vi = int(parts[0])
                deltas[vi] = (float(parts[1]) * scale, float(parts[2]) * scale, float(parts[3]) * scale)
    return deltas


def v_add(a, b):
    return [a[0] + b[0], a[1] + b[1], a[2] + b[2]]


def v_sub(a, b):
    return [a[0] - b[0], a[1] - b[1], a[2] - b[2]]


def v_cross(a, b):
    return [
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    ]


def v_dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def v_length(a):
    return math.sqrt(max(0.0, v_dot(a, a)))


def v_normalize(a):
    length = v_length(a)
    if length < 1e-9:
        return [0.0, 1.0, 0.0]
    return [a[0] / length, a[1] / length, a[2] / length]


def quat_normalize(q):
    ln = math.sqrt(max(1e-18, q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]))
    return [q[0] / ln, q[1] / ln, q[2] / ln, q[3] / ln]


def mat3_to_quat_xyzw(col0, col1, col2):
    m00, m10, m20 = col0
    m01, m11, m21 = col1
    m02, m12, m22 = col2
    tr = m00 + m11 + m22
    if tr > 0.0:
        s = math.sqrt(tr + 1.0) * 2.0
        qw = 0.25 * s
        qx = (m21 - m12) / s
        qy = (m02 - m20) / s
        qz = (m10 - m01) / s
    elif m00 > m11 and m00 > m22:
        s = math.sqrt(1.0 + m00 - m11 - m22) * 2.0
        qw = (m21 - m12) / s
        qx = 0.25 * s
        qy = (m01 + m10) / s
        qz = (m02 + m20) / s
    elif m11 > m22:
        s = math.sqrt(1.0 + m11 - m00 - m22) * 2.0
        qw = (m02 - m20) / s
        qx = (m01 + m10) / s
        qy = 0.25 * s
        qz = (m12 + m21) / s
    else:
        s = math.sqrt(1.0 + m22 - m00 - m11) * 2.0
        qw = (m10 - m01) / s
        qx = (m02 + m20) / s
        qy = (m12 + m21) / s
        qz = 0.25 * s
    return quat_normalize([qx, qy, qz, qw])


def quat_dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]


def quat_conj(q):
    return [-q[0], -q[1], -q[2], q[3]]


def quat_multiply(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return [
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    ]


def quat_axis_angle(axis, angle_rad: float):
    u = v_normalize(axis)
    half = 0.5 * angle_rad
    s = math.sin(half)
    c = math.cos(half)
    return [u[0] * s, u[1] * s, u[2] * s, c]


def quat_euler_xyz(rx: float, ry: float, rz: float):
    qx = quat_axis_angle([1.0, 0.0, 0.0], rx)
    qy = quat_axis_angle([0.0, 1.0, 0.0], ry)
    qz = quat_axis_angle([0.0, 0.0, 1.0], rz)
    return quat_multiply(quat_multiply(qy, qx), qz)


def shortest_arc_quat(from_u, to_u):
    cos_t = max(-1.0, min(1.0, v_dot(from_u, to_u)))
    if cos_t > 0.99995:
        return [0.0, 0.0, 0.0, 1.0]
    if cos_t < -0.99995:
        orthogonal = v_cross([0.0, 0.0, 1.0], from_u)
        if v_dot(orthogonal, orthogonal) < 1e-6:
            orthogonal = v_cross([0.0, 1.0, 0.0], from_u)
        orthogonal = v_normalize(orthogonal)
        return [orthogonal[0], orthogonal[1], orthogonal[2], 0.0]
    axis = v_cross(from_u, to_u)
    s = math.sqrt((1.0 + cos_t) * 2.0)
    inverse_s = 1.0 / s
    return quat_normalize([axis[0] * inverse_s, axis[1] * inverse_s, axis[2] * inverse_s, s * 0.5])


def quat_rotate_vector(q, v):
    qv = [v[0], v[1], v[2], 0.0]
    result = quat_multiply(quat_multiply(q, qv), quat_conj(q))
    return [result[0], result[1], result[2]]


def mat4_inverse_trs(position, quat_xyzw):
    inverse_q = quat_conj(quat_xyzw)
    qx, qy, qz, qw = inverse_q
    c0 = [1.0 - 2.0 * (qy * qy + qz * qz), 2.0 * (qx * qy + qz * qw), 2.0 * (qx * qz - qy * qw)]
    c1 = [2.0 * (qx * qy - qz * qw), 1.0 - 2.0 * (qx * qx + qz * qz), 2.0 * (qy * qz + qx * qw)]
    c2 = [2.0 * (qx * qz + qy * qw), 2.0 * (qy * qz - qx * qw), 1.0 - 2.0 * (qx * qx + qy * qy)]
    t = quat_rotate_vector(inverse_q, [-position[0], -position[1], -position[2]])
    return [
        c0[0],
        c0[1],
        c0[2],
        0.0,
        c1[0],
        c1[1],
        c1[2],
        0.0,
        c2[0],
        c2[1],
        c2[2],
        0.0,
        t[0],
        t[1],
        t[2],
        1.0,
    ]


def clip_attributions(data_clips: dict) -> str:
    """LICENSE.txt lines for the motion capture clips (CC BY sources must be credited)."""
    if not data_clips:
        return ""
    lines = ["", "Animation clips from motion capture (retargeted by scripts/content/retarget_humanoid_clips.py):"]
    for name, clip in data_clips.items():
        lines.append(f"- {name}: {clip['source']} ({clip['license']})")
    if any("Apache-2.0 OR MIT" in clip["license"] for clip in data_clips.values()):
        lines += [
            "",
            "The O3DE clips come from https://github.com/o3de/o3de/tree/development/Gems/MotionMatching/Assets/Animations",
            "under Apache-2.0 OR MIT, at your choice: see LICENSE.O3DE-Apache-2.0.txt and LICENSE.O3DE-MIT.txt.",
        ]
    if any(" + " in clip["source"] for clip in data_clips.values()):
        lines += [
            "",
            "A clip with several sources joins parts of those takes: planted feet are held in place over a join",
            "with leg IK, and turns, starts and stops may play faster than they were recorded.",
        ]
    if any("ACCAD" in clip["source"] for clip in data_clips.values()):
        lines += [
            "",
            "The ACCAD clips come from the Open Motion Project by ACCAD/The Ohio State University",
            "(https://accad.osu.edu/research/motion-lab/mocap-system-and-data), CC BY 3.0.",
        ]
    if any("mocap.cs.cmu.edu" in clip["source"] for clip in data_clips.values()):
        lines += [
            "",
            "The CMU clips: the data used in this project was obtained from mocap.cs.cmu.edu.",
            "The database was created with funding from NSF EIA-0196217.",
        ]
    return "\n".join(lines) + "\n"


IDENTITY = [0.0, 0.0, 0.0, 1.0]
BODY_VERTEX_COUNT = 13380  # the vertices of base.obj before its helper geometry
MACRO_TARGETS = {"male_avg.target.gz": 0.85, "cauc_male.target.gz": 0.50, "asian_male.target.gz": 0.50}

RIG_BONE_OF_VRM_BONE = {
    "hips": "pelvis",
    "spine": "spine_01",
    "chest": "spine_02",
    "upperChest": "spine_03",
    "neck": "neck_01",
    "head": "head",
    "leftShoulder": "clavicle_l",
    "leftUpperArm": "upperarm_l",
    "leftLowerArm": "lowerarm_l",
    "leftHand": "hand_l",
    "rightShoulder": "clavicle_r",
    "rightUpperArm": "upperarm_r",
    "rightLowerArm": "lowerarm_r",
    "rightHand": "hand_r",
    "leftUpperLeg": "thigh_l",
    "leftLowerLeg": "calf_l",
    "leftFoot": "foot_l",
    "leftToes": "ball_l",
    "rightUpperLeg": "thigh_r",
    "rightLowerLeg": "calf_r",
    "rightFoot": "foot_r",
    "rightToes": "ball_r",
}
VRM_BONE_OF_RIG_BONE = {rig_bone: vrm_bone for vrm_bone, rig_bone in RIG_BONE_OF_VRM_BONE.items()}

# The height of the hips in every clip pose of a character that stands.
STANDING_HIPS_HEIGHT = 0.94

# A pose: the hips position, and per VRM bone the rotation away from the T-pose, local to its parent.
Pose = tuple[list[float], dict[str, list[float]]]


@dataclasses.dataclass
class BaseMesh:
    vertices_m: list[list[float]]  # feet on y = 0
    vertices_of_group: dict[str, set[int]]
    floor_y_m: float


def read_base_mesh(path: pathlib.Path) -> tuple[list[list[float]], dict[str, set[int]]]:
    """Vertices in decimetres, and the vertices that the faces of each group use."""
    vertices: list[list[float]] = []
    vertices_of_group: dict[str, set[int]] = {}
    group = "default"
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith("v "):
            vertices.append([float(value) for value in line.split()[1:4]])
        elif line.startswith("g "):
            group = line.split()[1]
            vertices_of_group.setdefault(group, set())
        elif line.startswith("f "):
            corners = {int(corner.split("/")[0]) - 1 for corner in line.split()[1:]}
            vertices_of_group.setdefault(group, set()).update(corners)
    return vertices, vertices_of_group


def load_base_mesh(source_directory: pathlib.Path) -> BaseMesh:
    vertices, vertices_of_group = read_base_mesh(source_directory / "base.obj")
    for target_file, weight in MACRO_TARGETS.items():
        for index, delta in load_target_gz(source_directory / target_file, weight).items():
            if 0 <= index < len(vertices):
                vertices[index] = v_add(vertices[index], delta)
    floor_y = min(
        min(vertex[1] for vertex in vertices[:BODY_VERTEX_COUNT]),
        min(vertices[index][1] for index in vertices_of_group["helper-tights"]),
    )
    vertices_m = [[x * 0.1, (y - floor_y) * 0.1, z * 0.1] for x, y, z in vertices]
    return BaseMesh(vertices_m, vertices_of_group, floor_y * 0.1)


def bone_end_position(end: dict, mesh: BaseMesh) -> list[float]:
    """Where a bone's head or tail is: the centre of the mesh vertices that the rig file names for it."""
    vertices: set[int] | list[int] = []
    strategy = end.get("strategy", "")
    if strategy == "CUBE":
        if end["cube_name"] == "joint-ground":
            return [0.0, 0.0, 0.0]
        vertices = mesh.vertices_of_group.get(end["cube_name"], [])
    elif strategy in ("MEAN", "VERTEX"):
        vertices = end.get("vertex_indices", [])
        if isinstance(vertices, int):
            vertices = [vertices]
    if vertices:
        share = 1.0 / len(vertices)
        return [sum(mesh.vertices_m[index][axis] for index in vertices) * share for axis in range(3)]
    x, y, z = end.get("default_position", [0.0, 0.0, 0.0])  # Blender axes: Z up
    return [x, z - mesh.floor_y_m, -y]


def bone_rotation(head: list[float], tail: list[float]) -> list[float]:
    """World rotation whose +Y runs along the bone."""
    y_axis = v_normalize(v_sub(tail, head))
    hint = [0.0, 0.0, 1.0] if abs(y_axis[2]) < 0.92 else [1.0, 0.0, 0.0]
    x_axis = v_normalize(v_cross(y_axis, hint))
    z_axis = v_normalize(v_cross(x_axis, y_axis))
    return mat3_to_quat_xyzw(x_axis, y_axis, z_axis)


@dataclasses.dataclass
class Skeleton:
    """The bind pose, every parent before its children. A root has the parent -1."""

    names: list[str]
    parents: list[int]
    world_positions: list[list[float]]
    world_rotations: list[list[float]]
    index: dict[str, int]
    local_positions: list[list[float]]
    local_rotations: list[list[float]]

    def position(self, name: str) -> list[float]:
        return self.world_positions[self.index[name]]


def parents_first(rig: dict) -> list[str]:
    """Always the first bone by name whose parent is placed, so the order never changes."""
    ordered: list[str] = []
    remaining = sorted(rig)
    while remaining:
        placeable = next(name for name in remaining if rig[name].get("parent", "") in ("", *ordered))
        ordered.append(placeable)
        remaining.remove(placeable)
    return ordered


def build_skeleton(rig: dict, mesh: BaseMesh) -> Skeleton:
    names = parents_first(rig)
    index = {name: position for position, name in enumerate(names)}
    parents = [index[rig[name]["parent"]] if rig[name].get("parent") else -1 for name in names]
    world_positions, world_rotations = [], []
    for name in names:
        is_root = name == "Root"
        head, tail = (bone_end_position(rig[name][end], mesh) for end in ("head", "tail"))
        world_positions.append([0.0, 0.0, 0.0] if is_root else head)
        world_rotations.append(IDENTITY if is_root else bone_rotation(head, tail))
    local_positions, local_rotations = [], []
    for bone, parent in enumerate(parents):
        if parent < 0:
            local_positions.append(world_positions[bone])
            local_rotations.append(world_rotations[bone])
            continue
        to_parent = quat_conj(world_rotations[parent])
        offset = v_sub(world_positions[bone], world_positions[parent])
        local_positions.append(quat_rotate_vector(to_parent, offset))
        local_rotations.append(quat_normalize(quat_multiply(to_parent, world_rotations[bone])))
    return Skeleton(names, parents, world_positions, world_rotations, index, local_positions, local_rotations)


def t_pose_world_rotations(skeleton: Skeleton) -> list[list[float]]:
    """The bind pose with straight arms along X and straight legs down. Segments within 4 degrees stay as they are."""
    rotations = list(skeleton.world_rotations)
    cos_4deg = math.cos(math.radians(4.0))

    def straighten(chain: list[str], wanted: list[float]) -> list[float]:
        """Turns every bone of the chain but the last. Returns the turn of the last segment."""
        swing = IDENTITY
        for name, child in itertools.pairwise(chain):
            segment = v_normalize(v_sub(skeleton.position(child), skeleton.position(name)))
            direction = v_normalize(quat_rotate_vector(swing, segment))
            if v_dot(direction, wanted) < cos_4deg:
                swing = quat_normalize(quat_multiply(shortest_arc_quat(direction, wanted), swing))
            bone = skeleton.index[name]
            rotations[bone] = quat_normalize(quat_multiply(swing, skeleton.world_rotations[bone]))
        return swing

    for side, outward in (("l", 1.0), ("r", -1.0)):
        swing = straighten([f"upperarm_{side}", f"lowerarm_{side}", f"hand_{side}"], [outward, 0.0, 0.0])
        hand = skeleton.index[f"hand_{side}"]
        rotations[hand] = quat_normalize(quat_multiply(swing, skeleton.world_rotations[hand]))
        straighten([f"thigh_{side}", f"calf_{side}", f"foot_{side}"], [0.0, -1.0, 0.0])
    return rotations


FINGER_CURL_DEG = {"index": (18, 24, 16), "middle": (24, 28, 18), "ring": (28, 30, 20), "pinky": (30, 32, 20)}
THUMB_CURL_DEG = (22, 10, 8)


def relaxed_finger_rotations(skeleton: Skeleton) -> dict[int, list[float]]:
    """Local rotations of a loosely curled hand: the bind pose spreads the fingers, and no clip moves them."""
    rotations: dict[int, list[float]] = {}

    def curl(finger: str, side: str, axis: list[float], angles_deg: tuple[int, ...]) -> None:
        for joint, angle_deg in enumerate(angles_deg, start=1):
            bone = skeleton.index[f"{finger}_0{joint}_{side}"]
            half = 0.5 * math.radians(angle_deg)
            turn = [*(math.sin(half) * c for c in v_normalize(axis)), math.cos(half)]
            to_parent = quat_conj(skeleton.world_rotations[skeleton.parents[bone]])
            curled = quat_multiply(turn, skeleton.world_rotations[bone])
            rotations[bone] = quat_normalize(quat_multiply(to_parent, curled))

    for side in ("l", "r"):
        joints = {
            f"{finger}_{joint}": skeleton.position(f"{finger}_0{joint}_{side}")
            for finger in ("thumb", "index", "middle", "ring")
            for joint in (1, 2, 3)
        }
        bend = [0.0, 0.0, 0.0]
        for finger in ("index", "middle", "ring"):
            first = v_sub(joints[f"{finger}_2"], joints[f"{finger}_1"])
            second = v_sub(joints[f"{finger}_3"], joints[f"{finger}_2"])
            bend = v_add(bend, v_normalize(v_cross(first, second)))
        for finger, angles_deg in FINGER_CURL_DEG.items():
            curl(finger, side, bend, angles_deg)
        thumb = v_sub(joints["thumb_3"], joints["thumb_1"])
        closing = v_cross(thumb, v_sub(joints["index_3"], joints["thumb_1"]))
        curl("thumb", side, closing, THUMB_CURL_DEG)
    return rotations


class GlbBuffer:
    """The binary part of the GLB with its buffer views and accessors, all floats."""

    COMPONENTS = {"SCALAR": 1, "VEC3": 3, "VEC4": 4, "MAT4": 16}

    def __init__(self) -> None:
        self.data = bytearray()
        self.views: list[dict] = []
        self.accessors: list[dict] = []

    def add(self, values: list[float], accessor_type: str) -> int:
        """Returns the index of the new accessor."""
        raw = struct.pack(f"<{len(values)}f", *values)
        self.views.append({"buffer": 0, "byteOffset": len(self.data), "byteLength": len(raw)})
        self.data.extend(raw)
        count = len(values) // self.COMPONENTS[accessor_type]
        self.accessors.append(
            {"bufferView": len(self.views) - 1, "componentType": 5126, "count": count, "type": accessor_type}
        )
        return len(self.accessors) - 1

    def add_times(self, times: list[float]) -> int:
        accessor = self.add(times, "SCALAR")
        self.accessors[accessor] |= {"min": [times[0]], "max": [times[-1]]}
        return accessor


@dataclasses.dataclass
class ClipBuilder:
    skeleton: Skeleton
    t_pose_rotations: list[list[float]]
    finger_rotations: dict[int, list[float]]
    buffer: GlbBuffer

    def pelvis_position(self, hips: list[float]) -> list[float]:
        pelvis = self.skeleton.position("pelvis")
        scale = pelvis[1] / STANDING_HIPS_HEIGHT
        return v_add(pelvis, [hips[0] * scale, (hips[1] - STANDING_HIPS_HEIGHT) * scale, hips[2] * scale])

    def local_rotations(self, pose_rotations: dict[str, list[float]]) -> list[list[float]]:
        """The rotation of every bone relative to its parent. Bones that VRM does not name keep their bind pose."""
        turns_from_t_pose: list[list[float]] = []
        world_rotations: list[list[float]] = []
        local_rotations: list[list[float]] = []
        for bone, name in enumerate(self.skeleton.names):
            parent = self.skeleton.parents[bone]
            parent_turn = turns_from_t_pose[parent] if parent >= 0 else IDENTITY
            parent_rotation = world_rotations[parent] if parent >= 0 else IDENTITY
            vrm_bone = VRM_BONE_OF_RIG_BONE.get(name)
            turn = quat_normalize(quat_multiply(parent_turn, pose_rotations.get(vrm_bone, IDENTITY)))
            if vrm_bone:
                world = quat_normalize(quat_multiply(turn, self.t_pose_rotations[bone]))
                local = quat_normalize(quat_multiply(quat_conj(parent_rotation), world))
            else:
                local = self.skeleton.local_rotations[bone]
                world = quat_normalize(quat_multiply(parent_rotation, local))
            turns_from_t_pose.append(turn)
            world_rotations.append(world)
            local_rotations.append(local)
        return local_rotations

    def build(self, name: str, duration_sec: float, poses: list[Pose]) -> dict:
        """Writes the clip's samples to the buffer. Returns its glTF animation."""
        animation: dict = {"name": name, "samplers": [], "channels": []}

        def add_channel(bone: int, path: str, times: int, values: list[list[float]]) -> None:
            flat = [component for value in values for component in value]
            output = self.buffer.add(flat, "VEC3" if path == "translation" else "VEC4")
            animation["samplers"].append({"input": times, "output": output, "interpolation": "LINEAR"})
            sampler = len(animation["samplers"]) - 1
            animation["channels"].append({"sampler": sampler, "target": {"node": bone, "path": path}})

        last = len(poses) - 1
        times = self.buffer.add_times([duration_sec * sample / last for sample in range(len(poses))])
        pelvis_positions = [self.pelvis_position(hips) for hips, _ in poses]
        add_channel(self.skeleton.index["pelvis"], "translation", times, pelvis_positions)
        rotations_per_sample = [self.local_rotations(rotations) for _, rotations in poses]
        for bone, rotations in enumerate(zip(*rotations_per_sample, strict=True)):
            bind = self.skeleton.local_rotations[bone]
            if any(abs(quat_dot(rotation, bind)) < 0.999995 for rotation in rotations):
                add_channel(bone, "rotation", times, rotations)
        first_and_last = self.buffer.add_times([0.0, duration_sec])
        for bone, rotation in self.finger_rotations.items():
            add_channel(bone, "rotation", first_and_last, [rotation, rotation])
        return animation


def relaxed_arms(left_forward: float, right_forward: float, elbow: float) -> dict:
    return {
        "leftUpperArm": quat_euler_xyz(left_forward, 0.0, -1.22),
        "rightUpperArm": quat_euler_xyz(right_forward, 0.0, 1.22),
        "leftLowerArm": quat_euler_xyz(-elbow, 0.25, 0.0),
        "rightLowerArm": quat_euler_xyz(-elbow, -0.25, 0.0),
    }


def smoothstep(x: float) -> float:
    return x * x * (3.0 - 2.0 * x)


def pose_wave_upper(phase: float) -> Pose:
    wave = math.sin(phase * 4.0 * math.pi)
    rotations = {
        "spine": quat_euler_xyz(0.0, 0.05, 0.04),
        "chest": quat_euler_xyz(0.0, 0.06, 0.04),
        "leftUpperArm": quat_euler_xyz(0.0, 0.0, -1.22),
        "leftLowerArm": quat_euler_xyz(-0.25, 0.2, 0.0),
        "rightUpperArm": quat_euler_xyz(-0.18, 0.0, -0.45),
        "rightLowerArm": quat_euler_xyz(-0.20, 0.0, -1.15 + 0.34 * wave),
        "head": quat_euler_xyz(0.0, -0.08, 0.06 * wave),
    }
    return [0.0, STANDING_HIPS_HEIGHT, 0.0], rotations


def pose_hit_additive(phase: float) -> Pose:
    recoil = math.sin(phase * math.pi)
    rotations = {
        "spine": quat_euler_xyz(-0.22 * recoil, 0.14 * recoil, 0.0),
        "chest": quat_euler_xyz(-0.26 * recoil, 0.18 * recoil, 0.0),
        "head": quat_euler_xyz(-0.30 * recoil, -0.12 * recoil, 0.0),
    }
    return [0.0, STANDING_HIPS_HEIGHT, 0.0], rotations


def pose_roll_root_motion(phase: float) -> Pose:
    z_travel = 2.4 * smoothstep(phase)
    tuck = math.sin(phase * math.pi)
    rotations = relaxed_arms(-0.7 * tuck, -0.7 * tuck, 0.9 * tuck + 0.2)
    rotations["hips"] = quat_euler_xyz(phase * 2.0 * math.pi, 0.0, 0.0)
    rotations["spine"] = quat_euler_xyz(0.65 * tuck, 0.0, 0.0)
    rotations["chest"] = quat_euler_xyz(0.55 * tuck, 0.0, 0.0)
    rotations["leftUpperLeg"] = quat_euler_xyz(-1.1 * tuck, 0.0, 0.0)
    rotations["rightUpperLeg"] = quat_euler_xyz(-1.1 * tuck, 0.0, 0.0)
    rotations["leftLowerLeg"] = quat_euler_xyz(1.5 * tuck, 0.0, 0.0)
    rotations["rightLowerLeg"] = quat_euler_xyz(1.5 * tuck, 0.0, 0.0)
    return [0.0, STANDING_HIPS_HEIGHT - 0.48 * tuck, z_travel], rotations


def pose_get_up_front(phase: float) -> Pose:
    remaining = 1.0 - smoothstep(phase)
    rotations = relaxed_arms(-0.9 * remaining, -0.9 * remaining, 1.1 * remaining + 0.2)
    rotations["hips"] = quat_euler_xyz(1.45 * remaining, 0.0, 0.0)
    rotations["spine"] = quat_euler_xyz(0.35 * math.sin(phase * math.pi), 0.0, 0.0)
    rotations["leftUpperLeg"] = quat_euler_xyz(-0.8 * math.sin(phase * math.pi), 0.0, 0.0)
    rotations["rightUpperLeg"] = quat_euler_xyz(-0.5 * math.sin(phase * math.pi), 0.0, 0.0)
    rotations["leftLowerLeg"] = quat_euler_xyz(1.1 * math.sin(phase * math.pi), 0.0, 0.0)
    rotations["rightLowerLeg"] = quat_euler_xyz(0.8 * math.sin(phase * math.pi), 0.0, 0.0)
    return [0.0, 0.18 * remaining + STANDING_HIPS_HEIGHT * (1.0 - remaining), 0.0], rotations


def pose_get_up_back(phase: float) -> Pose:
    remaining = 1.0 - smoothstep(phase)
    rotations = relaxed_arms(0.6 * remaining, 0.6 * remaining, 0.9 * remaining + 0.2)
    rotations["hips"] = quat_euler_xyz(-1.45 * remaining, 0.0, 0.0)
    rotations["spine"] = quat_euler_xyz(0.55 * math.sin(phase * math.pi), 0.0, 0.0)
    rotations["leftUpperLeg"] = quat_euler_xyz(-0.9 * math.sin(phase * math.pi), 0.0, 0.0)
    rotations["rightUpperLeg"] = quat_euler_xyz(-0.9 * math.sin(phase * math.pi), 0.0, 0.0)
    rotations["leftLowerLeg"] = quat_euler_xyz(1.3 * math.sin(phase * math.pi), 0.0, 0.0)
    rotations["rightLowerLeg"] = quat_euler_xyz(1.3 * math.sin(phase * math.pi), 0.0, 0.0)
    return [0.0, 0.18 * remaining + STANDING_HIPS_HEIGHT * (1.0 - remaining), 0.0], rotations


PROCEDURAL_CLIPS = [  # name, seconds, samples, pose at a phase from 0 to 1
    ("WaveUpperBody", 1.20, 17, pose_wave_upper),
    ("HitAdditive", 0.40, 9, pose_hit_additive),
    ("RollRootMotion", 0.80, 17, pose_roll_root_motion),
    ("GetUpFront", 0.70, 15, pose_get_up_front),
    ("GetUpBack", 0.70, 15, pose_get_up_back),
]


def read_data_clips(clips_directory: pathlib.Path) -> dict[str, dict]:
    clips = {
        path.name.removesuffix(".json.gz"): json.loads(gzip.decompress(path.read_bytes()))
        for path in sorted(clips_directory.glob("*.json.gz"))
    }
    for name, *_ in PROCEDURAL_CLIPS:
        if name in clips:
            raise SystemExit(f"[mpfb2] mpfb2_human_clips/{name}.json.gz has the name of a procedural clip")
    return clips


def build_animations(builder: ClipBuilder, data_clips: dict[str, dict]) -> list[dict]:
    animations = []
    for name, duration_sec, sample_count, pose_at in PROCEDURAL_CLIPS:
        poses = [pose_at(sample / (sample_count - 1)) for sample in range(sample_count)]
        animations.append(builder.build(name, duration_sec, poses))
    for name, clip in data_clips.items():
        poses = [
            (frame["hips"], {bone: quat_normalize(rotation) for bone, rotation in frame["rotations"].items()})
            for frame in clip["frames"]
        ]
        animations.append(builder.build(name, (len(poses) - 1) / clip["fps"], poses))
    return animations


def skeleton_nodes(skeleton: Skeleton) -> list[dict]:
    nodes: list[dict] = []
    for bone, name in enumerate(skeleton.names):
        node = {
            "name": name,
            "translation": skeleton.local_positions[bone],
            "rotation": skeleton.local_rotations[bone],
        }
        if bone in skeleton.parents:
            node["children"] = [child for child, parent in enumerate(skeleton.parents) if parent == bone]
        nodes.append(node)
    return nodes


def write_glb(path: pathlib.Path, document: dict, binary: bytes) -> None:
    text = json.dumps(document, separators=(",", ":")).encode("utf-8")
    text += b" " * (-len(text) % 4)
    with open(path, "wb") as file:
        file.write(struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(text) + 8 + len(binary)))
        file.write(struct.pack("<II", len(text), 0x4E4F534A) + text)
        file.write(struct.pack("<II", len(binary), 0x004E4942) + binary)


def main() -> None:
    output_directory = pathlib.Path(__file__).resolve().parents[2] / "engine/content" / "models" / "mpfb2_human"
    source_directory = output_directory / "source"
    ensure_raw_files(source_directory)
    rig = json.loads((source_directory / "rig.game_engine.json").read_text(encoding="utf-8"))
    skeleton = build_skeleton(rig, load_base_mesh(source_directory))
    data_clips = read_data_clips(pathlib.Path(__file__).with_name("mpfb2_human_clips"))

    buffer = GlbBuffer()
    inverse_bind_matrices = [
        component
        for position, rotation in zip(skeleton.world_positions, skeleton.world_rotations, strict=True)
        for component in mat4_inverse_trs(position, rotation)
    ]
    skin = {
        "name": "MpfbGameEngineRig",
        "skeleton": 0,
        "joints": list(range(len(skeleton.names))),
        "inverseBindMatrices": buffer.add(inverse_bind_matrices, "MAT4"),
    }
    builder = ClipBuilder(skeleton, t_pose_world_rotations(skeleton), relaxed_finger_rotations(skeleton), buffer)
    animations = build_animations(builder, data_clips)
    document = {
        "asset": {
            "version": "2.0",
            "generator": "PlanaEngine MPFB2 Official CC0 Builder",
            "copyright": "CC0 1.0 Universal (MakeHuman / MPFB2 Community)",
        },
        "scene": 0,
        "scenes": [{"name": "Mpfb2HumanSkeleton", "nodes": [0]}],
        "nodes": skeleton_nodes(skeleton),
        "skins": [skin],
        "animations": animations,
        "buffers": [{"byteLength": len(buffer.data)}],
        "bufferViews": buffer.views,
        "accessors": buffer.accessors,
    }
    glb_path = output_directory / "mpfb2_human.glb"
    write_glb(glb_path, document, buffer.data)
    (output_directory / "LICENSE.txt").write_text(
        "mpfb2_human.glb\n"
        "License: CC0 1.0 Universal (Public Domain)\n"
        "Source: MakeHuman / MPFB2 (https://github.com/makehumancommunity/mpfb2)\n"
        "Rig: MPFB2 Game-Engine 53-bone humanoid skeleton (no meshes) + animation clips.\n"
        + clip_attributions(data_clips),
        encoding="utf-8",
    )
    print(
        f"[mpfb2] Wrote {glb_path} ({glb_path.stat().st_size / 1024:.1f} KB, "
        f"{len(skeleton.names)} bones, {len(animations)} clips)"
    )


if __name__ == "__main__":
    refuse_arguments(__doc__)
    main()
