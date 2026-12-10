#!/usr/bin/env python3
"""Retargets motion capture (BVH) and glTF/GLB humanoid clips onto the standard mannequin's humanoid bones.

The result is one gzip-compressed JSON file per clip in content/models/mpfb2_human/clips/, which
scripts/generate_mpfb2_human.py bakes into mpfb2_human.glb in place of its procedural clips. Each frame holds the hips
position (in the builder's normalized space: standing hips at 0.94) and, per VRM humanoid bone, the rotation relative
to the T-pose, local to the humanoid parent bone (the builder's pose function format).

How the source is read:
- Humanoid bones are found from the joint hierarchy (hips = first joint with two leg chains and a spine chain;
  left/right from the joint names), so any BVH or glTF skeleton works without a name table.
- The source rest pose is turned into a T-pose the same way the builder calibrates the mannequin (arms along +-X,
  legs along -Y, feet along the mannequin's foot direction; spine and neck segments along the mannequin's bind
  torso), so A-pose and T-pose rigs both work.
- Torso lean: an entry with "match_torso_lean": true swings the torso each frame so the mannequin's pelvis-to-head
  line leans as the source's does (rigs whose spine joints sit where the mannequin's do not: O3DE).
- Arm smoothing: an entry with "smooth_arms_hz" low-passes the arm and head rotations at that cutoff (takes whose arms
  flick between swings: O3DE); pelvis, spine and legs are untouched.
- The character is turned to face +Z with its left side on +X (glTF's convention; the cooker turns every model to the
  engine's -Z forward).
- Loops: a looping clip is cut from a long take at the two most similar frames about one gait cycle apart, its
  root drift is removed (in place), and the seam residual is spread over the clip so it loops exactly.
- Mirror: a spec entry with "mirror": true also writes <name>Mirror, the clip mirrored left-right (motion matching
  takes, so turns and strides exist both ways).

Usage (raw downloads stay in the gitignored downloads/ folder at the repository root):
  python scripts/retarget_humanoid_clips.py --spec scripts/humanoid_clip_sources.json
Only the standard library is used.
"""

from __future__ import annotations

import argparse
import gzip
import json
import math
import pathlib
import struct
import sys

Quat = list[float]  # [x, y, z, w]
Vector = list[float]

STANDING_HIPS_NORMALIZED = 0.94

# VRM humanoid parent of each bone the builder animates.
HUMANOID_PARENT = {
    "hips": None,
    "spine": "hips",
    "chest": "spine",
    "upperChest": "chest",
    "neck": "upperChest",
    "head": "neck",
    "leftShoulder": "upperChest",
    "leftUpperArm": "leftShoulder",
    "leftLowerArm": "leftUpperArm",
    "leftHand": "leftLowerArm",
    "rightShoulder": "upperChest",
    "rightUpperArm": "rightShoulder",
    "rightLowerArm": "rightUpperArm",
    "rightHand": "rightLowerArm",
    "leftUpperLeg": "hips",
    "leftLowerLeg": "leftUpperLeg",
    "leftFoot": "leftLowerLeg",
    "leftToes": "leftFoot",
    "rightUpperLeg": "hips",
    "rightLowerLeg": "rightUpperLeg",
    "rightFoot": "rightLowerLeg",
    "rightToes": "rightFoot",
}
HUMANOID_ORDER = list(HUMANOID_PARENT.keys())


# ----------------------------------------------------------------------------------------------- math


def v_add(a: Vector, b: Vector) -> Vector:
    return [a[0] + b[0], a[1] + b[1], a[2] + b[2]]


def v_sub(a: Vector, b: Vector) -> Vector:
    return [a[0] - b[0], a[1] - b[1], a[2] - b[2]]


def v_scale(a: Vector, s: float) -> Vector:
    return [a[0] * s, a[1] * s, a[2] * s]


def v_dot(a: Vector, b: Vector) -> float:
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def v_cross(a: Vector, b: Vector) -> Vector:
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def v_length(a: Vector) -> float:
    return math.sqrt(v_dot(a, a))


def v_normalize(a: Vector) -> Vector:
    length = v_length(a)
    return [a[0] / length, a[1] / length, a[2] / length] if length > 1e-12 else [0.0, 0.0, 0.0]


def q_identity() -> Quat:
    return [0.0, 0.0, 0.0, 1.0]


def q_normalize(q: Quat) -> Quat:
    length = math.sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3])
    return [q[0] / length, q[1] / length, q[2] / length, q[3] / length] if length > 1e-12 else q_identity()


def q_conj(q: Quat) -> Quat:
    return [-q[0], -q[1], -q[2], q[3]]


def q_multiply(a: Quat, b: Quat) -> Quat:
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return [
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    ]


def q_axis_angle(axis: Vector, angle_rad: float) -> Quat:
    n = v_normalize(axis)
    s = math.sin(angle_rad * 0.5)
    return [n[0] * s, n[1] * s, n[2] * s, math.cos(angle_rad * 0.5)]


def q_rotate(q: Quat, v: Vector) -> Vector:
    u = [q[0], q[1], q[2]]
    t = v_scale(v_cross(u, v), 2.0)
    return v_add(v_add(v, v_scale(t, q[3])), v_cross(u, t))


def q_shortest_arc(from_direction: Vector, to_direction: Vector) -> Quat:
    a = v_normalize(from_direction)
    b = v_normalize(to_direction)
    d = v_dot(a, b)
    if d < -0.999999:
        axis = v_cross([1.0, 0.0, 0.0], a)
        if v_length(axis) < 1e-6:
            axis = v_cross([0.0, 1.0, 0.0], a)
        return q_axis_angle(axis, math.pi)
    c = v_cross(a, b)
    return q_normalize([c[0], c[1], c[2], 1.0 + d])


def q_log(q: Quat) -> Vector:
    """Scaled angle-axis (radians), the shortest way round."""
    if q[3] < 0.0:
        q = [-q[0], -q[1], -q[2], -q[3]]
    s = math.sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2])
    if s < 1e-9:
        return [q[0] * 2.0, q[1] * 2.0, q[2] * 2.0]
    angle = 2.0 * math.atan2(s, q[3])
    return [q[0] * angle / s, q[1] * angle / s, q[2] * angle / s]


def q_exponential(v: Vector) -> Quat:
    angle = v_length(v)
    if angle < 1e-9:
        return q_normalize([v[0] * 0.5, v[1] * 0.5, v[2] * 0.5, 1.0])
    s = math.sin(angle * 0.5) / angle
    return [v[0] * s, v[1] * s, v[2] * s, math.cos(angle * 0.5)]


def q_slerp(a: Quat, b: Quat, t: float) -> Quat:
    if a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3] < 0.0:
        b = [-b[0], -b[1], -b[2], -b[3]]
    return q_normalize(q_multiply(q_exponential(v_scale(q_log(q_multiply(b, q_conj(a))), t)), a))


def q_angle_between(a: Quat, b: Quat) -> float:
    return v_length(q_log(q_multiply(b, q_conj(a))))


def q_yaw_of(q: Quat) -> float:
    """Heading (radians about +Y, 0 = facing +Z) of the forward axis +Z rotated by q."""
    f = q_rotate(q, [0.0, 0.0, 1.0])
    return math.atan2(f[0], f[2])


def q_euler_axis(axis_letter: str, deg: float) -> Quat:
    axis = {"X": [1.0, 0.0, 0.0], "Y": [0.0, 1.0, 0.0], "Z": [0.0, 0.0, 1.0]}[axis_letter]
    return q_axis_angle(axis, math.radians(deg))


# ----------------------------------------------------------------------------------------------- source skeletons


class Take:
    """A source skeleton with sampled local transforms (frames x joints)."""

    def __init__(self) -> None:
        self.names: list[str] = []
        self.parents: list[int] = []
        self.rest_translation: list[Vector] = []
        self.rest_rotation: list[Quat] = []
        self.fps = 30.0
        self.frame_translation: list[list[Vector]] = []
        self.frame_rotation: list[list[Quat]] = []

    def world(self, translations: list[Vector], rotations: list[Quat]) -> tuple[list[Vector], list[Quat]]:
        positions: list[Vector] = []
        world_rotations: list[Quat] = []
        for joint, parent in enumerate(self.parents):
            if parent < 0:
                positions.append(list(translations[joint]))
                world_rotations.append(q_normalize(rotations[joint]))
            else:
                positions.append(v_add(positions[parent], q_rotate(world_rotations[parent], translations[joint])))
                world_rotations.append(q_normalize(q_multiply(world_rotations[parent], rotations[joint])))
        return positions, world_rotations


def read_bvh(path: pathlib.Path, target_fps: float) -> Take:
    tokens = path.read_text(encoding="utf-8", errors="replace").split()
    take = Take()
    channels: list[list[str]] = []
    stack: list[int] = []
    index = 0
    pending_end_site = False
    while index < len(tokens):
        token = tokens[index]
        if token in ("ROOT", "JOINT"):
            take.names.append(tokens[index + 1])
            take.parents.append(stack[-1] if stack else -1)
            take.rest_translation.append([0.0, 0.0, 0.0])
            take.rest_rotation.append(q_identity())
            channels.append([])
            index += 2
        elif token == "End":
            pending_end_site = True
            index += 2
        elif token == "{":
            stack.append(-2 if pending_end_site else len(take.names) - 1)
            pending_end_site = False
            index += 1
        elif token == "}":
            stack.pop()
            index += 1
        elif token == "OFFSET":
            if stack and stack[-1] >= 0:
                take.rest_translation[stack[-1]] = [float(tokens[index + k]) for k in (1, 2, 3)]
            index += 4
        elif token == "CHANNELS":
            count = int(tokens[index + 1])
            channels[stack[-1]] = tokens[index + 2 : index + 2 + count]
            index += 2 + count
        elif token == "MOTION":
            index += 1
            break
        else:
            index += 1
    # The stack holds -2 for End Site blocks; parents of real joints never point at them.
    frame_count = int(tokens[index + 1])  # "Frames: N"
    frame_time = float(tokens[index + 4])  # "Frame Time: t"
    index += 5
    values = [float(t) for t in tokens[index:]]
    stride = sum(len(c) for c in channels)
    source_fps = 1.0 / frame_time
    step = max(1, round(source_fps / target_fps))
    take.fps = source_fps / step
    for frame in range(0, frame_count, step):
        cursor = frame * stride
        translations: list[Vector] = []
        rotations: list[Quat] = []
        for joint, joint_channels in enumerate(channels):
            translation = list(take.rest_translation[joint])
            rotation = q_identity()
            position_seen = False
            for channel in joint_channels:
                value = values[cursor]
                cursor += 1
                axis = channel[0].upper()
                if channel.lower().endswith("position"):
                    if not position_seen:
                        translation = [0.0, 0.0, 0.0]
                        position_seen = True
                    translation["XYZ".index(axis)] = value
                else:
                    rotation = q_multiply(rotation, q_euler_axis(axis, value))
            translations.append(translation)
            rotations.append(q_normalize(rotation))
        take.frame_translation.append(translations)
        take.frame_rotation.append(rotations)
    return take


# CMU motion capture: ASF lengths are in units of 1/0.45 inch.
ASF_LENGTH_UNIT_M = 0.0254 / 0.45
# CMU bone names start with l or r for the side: lfemur, rhumerus.
ASF_SIDED_PARTS = (
    "hipjoint",
    "femur",
    "tibia",
    "foot",
    "toes",
    "clavicle",
    "humerus",
    "radius",
    "wrist",
    "hand",
    "fingers",
    "thumb",
)


def asf_joint_name(name: str) -> str:
    """lfemur -> left_femur, so side_of() reads the side the way it does for other rigs."""
    for prefix, side in (("l", "left_"), ("r", "right_")):
        if name.startswith(prefix) and name[1:] in ASF_SIDED_PARTS:
            return side + name[1:]
    return name


def asf_euler(axes: list[str], degrees: list[float]) -> Quat:
    """ASF/AMC Euler angles: the first listed axis turns first (rx ry rz -> Rz * Ry * Rx)."""
    rotation = q_identity()
    for axis, value in zip(axes, degrees, strict=True):
        rotation = q_multiply(q_euler_axis(axis.upper(), value), rotation)
    return rotation


def read_asf_amc(skeleton_path: pathlib.Path, motion_path: pathlib.Path, source_fps: float, target_fps: float) -> Take:
    """Reads a CMU ASF skeleton and one of its AMC takes. Each bone with degrees of freedom becomes a joint at the
    bone's start (where it turns); a bone without any turns with its parent, so it only lengthens the offset of its
    children. Leaf bones get an end joint so their direction is known."""
    bones: dict[str, dict] = {}
    children: dict[str, list[str]] = {"root": []}
    root_axes: list[str] = []
    section = ""
    current: dict | None = None
    for raw in skeleton_path.read_text(encoding="utf-8", errors="replace").splitlines():
        words = raw.split()
        if not words or words[0].startswith("#"):
            continue
        if words[0].startswith(":"):
            section = words[0]
            if section == ":root":
                current = None
            continue
        if section == ":root" and words[0] == "order":
            root_axes = [word[1].lower() for word in words[1:] if word.upper().startswith("R")]
        elif section == ":bonedata":
            if words[0] == "begin":
                current = {"dof": [], "axis": [0.0, 0.0, 0.0], "axis_order": "XYZ"}
            elif words[0] == "end" and current is not None:
                bones[current["name"]] = current
                children.setdefault(current["name"], [])
                current = None
            elif current is not None and words[0] == "name":
                current["name"] = words[1]
            elif current is not None and words[0] == "direction":
                current["direction"] = [float(v) for v in words[1:4]]
            elif current is not None and words[0] == "length":
                current["length"] = float(words[1]) * ASF_LENGTH_UNIT_M
            elif current is not None and words[0] == "axis":
                current["axis"] = [float(v) for v in words[1:4]]
                current["axis_order"] = words[4] if len(words) > 4 else "XYZ"
            elif current is not None and words[0] == "dof":
                current["dof"] = [word[1].lower() for word in words[1:]]
        elif section == ":hierarchy" and words[0] not in ("begin", "end"):
            children.setdefault(words[0], []).extend(words[1:])

    take = Take()
    joint_of: dict[str, int] = {}
    # Per ASF bone: the joint that turns it, and the axis frame its AMC angles are given in.
    turning: dict[str, int] = {}
    frames_of: dict[str, Quat] = {}

    def add_joint(name: str, parent: int, offset: Vector) -> int:
        take.names.append(name)
        take.parents.append(parent)
        take.rest_translation.append(offset)
        take.rest_rotation.append(q_identity())
        return len(take.names) - 1

    joint_of["root"] = add_joint("root", -1, [0.0, 0.0, 0.0])

    def visit(bone_name: str, parent_joint: int, offset: Vector) -> None:
        bone = bones[bone_name]
        segment = v_scale(bone["direction"], bone["length"])
        if bone["dof"]:
            joint = add_joint(asf_joint_name(bone_name), parent_joint, offset)
            turning[bone_name] = joint
            frames_of[bone_name] = asf_euler(list(bone["axis_order"].lower()), bone["axis"])
            child_parent, child_offset = joint, segment
        else:
            child_parent, child_offset = parent_joint, v_add(offset, segment)
        if not children.get(bone_name):
            add_joint(asf_joint_name(bone_name) + "_end", child_parent, child_offset)
        for child in children.get(bone_name, []):
            visit(child, child_parent, child_offset)

    for child in children["root"]:
        visit(child, joint_of["root"], [0.0, 0.0, 0.0])

    frames: list[dict[str, list[float]]] = []
    for raw in motion_path.read_text(encoding="utf-8", errors="replace").splitlines():
        words = raw.split()
        if not words or words[0].startswith(("#", ":")):
            continue
        if len(words) == 1 and words[0].isdigit():
            frames.append({})
        elif frames:
            frames[-1][words[0]] = [float(v) for v in words[1:]]
    step = max(1, round(source_fps / target_fps))
    take.fps = source_fps / step
    for values in frames[::step]:
        translations = [list(t) for t in take.rest_translation]
        rotations = [q_identity() for _ in take.names]
        root = values.get("root", [0.0] * 6)
        translations[joint_of["root"]] = [v * ASF_LENGTH_UNIT_M for v in root[:3]]
        rotations[joint_of["root"]] = asf_euler(root_axes, root[3 : 3 + len(root_axes)])
        for bone_name, joint in turning.items():
            angles = values.get(bone_name, [0.0] * len(bones[bone_name]["dof"]))
            frame = frames_of[bone_name]
            rotations[joint] = q_normalize(
                q_multiply(q_multiply(frame, asf_euler(bones[bone_name]["dof"], angles)), q_conj(frame))
            )
        take.frame_translation.append(translations)
        take.frame_rotation.append(rotations)
    return take


def read_glb(path: pathlib.Path) -> tuple[dict, bytes]:
    data = path.read_bytes()
    if data[:4] == b"glTF":
        json_length = struct.unpack_from("<I", data, 12)[0]
        document = json.loads(data[20 : 20 + json_length])
        binary_offset = 20 + json_length
        binary = b""
        if binary_offset + 8 <= len(data):
            binary_length = struct.unpack_from("<I", data, binary_offset)[0]
            binary = data[binary_offset + 8 : binary_offset + 8 + binary_length]
        return document, binary
    document = json.loads(data)
    buffer_uri = document["buffers"][0].get("uri", "")
    return document, (path.parent / buffer_uri).read_bytes() if buffer_uri else b""


def read_accessor(document: dict, binary: bytes, accessor_index: int) -> list[list[float]]:
    accessor = document["accessors"][accessor_index]
    view = document["bufferViews"][accessor["bufferView"]]
    width = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[accessor["type"]]
    component_format, component_size = {5126: ("f", 4), 5123: ("H", 2), 5121: ("B", 1), 5122: ("h", 2)}[
        accessor["componentType"]
    ]
    stride = view.get("byteStride", width * component_size)
    base = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
    rows = []
    for item in range(accessor["count"]):
        row = list(struct.unpack_from(f"<{width}{component_format}", binary, base + item * stride))
        if component_format != "f" and accessor.get("normalized"):
            scale = {"H": 65535.0, "B": 255.0, "h": 32767.0}[component_format]
            row = [max(-1.0, v / scale) for v in row]
        rows.append(row)
    return rows


def glb_skeleton(document: dict) -> tuple[list[int], list[int]]:
    """Node indices of the first skin's joints (in parent-first order) and their parent positions in that list."""
    joints = list(document["skins"][0]["joints"])
    parent_of: dict[int, int] = {}
    for node_index, node in enumerate(document["nodes"]):
        for child in node.get("children", []):
            parent_of[child] = node_index
    joint_set = set(joints)
    ordered: list[int] = []
    remaining = list(joints)
    while remaining:
        for node_index in remaining:
            parent = parent_of.get(node_index, -1)
            while parent >= 0 and parent not in joint_set:
                parent = parent_of.get(parent, -1)
            if parent < 0 or parent in ordered:
                ordered.append(node_index)
                remaining.remove(node_index)
                break
    parents = []
    for node_index in ordered:
        parent = parent_of.get(node_index, -1)
        while parent >= 0 and parent not in joint_set:
            parent = parent_of.get(parent, -1)
        parents.append(ordered.index(parent) if parent >= 0 else -1)
    return ordered, parents


def node_world_of_ancestors(document: dict, node_index: int) -> tuple[Vector, Quat, float]:
    """World translation, rotation and uniform scale of the non-joint ancestors above a root joint."""
    parent_of: dict[int, int] = {}
    for index, node in enumerate(document["nodes"]):
        for child in node.get("children", []):
            parent_of[child] = index
    chain = []
    parent = parent_of.get(node_index, -1)
    while parent >= 0:
        chain.append(parent)
        parent = parent_of.get(parent, -1)
    position, rotation, scale = [0.0, 0.0, 0.0], q_identity(), 1.0
    for index in reversed(chain):
        node = document["nodes"][index]
        local_t = node.get("translation", [0.0, 0.0, 0.0])
        local_r = node.get("rotation", [0.0, 0.0, 0.0, 1.0])
        local_s = node.get("scale", [1.0, 1.0, 1.0])
        position = v_add(position, v_scale(q_rotate(rotation, local_t), scale))
        rotation = q_normalize(q_multiply(rotation, local_r))
        scale *= local_s[0]
    return position, rotation, scale


def read_glb_take(path: pathlib.Path, animation_name: str, target_fps: float) -> Take:
    document, binary = read_glb(path)
    ordered, parents = glb_skeleton(document)
    take = Take()
    take.parents = parents
    take.fps = target_fps
    nodes = document["nodes"]
    take.names = [nodes[n].get("name", f"node{n}") for n in ordered]
    take.rest_translation = [list(nodes[n].get("translation", [0.0, 0.0, 0.0])) for n in ordered]
    take.rest_rotation = [q_normalize(list(nodes[n].get("rotation", [0.0, 0.0, 0.0, 1.0]))) for n in ordered]
    # Fold the armature node above the root (often a 0.01 scale or a Z-up fix) into the root joint.
    root_position, root_rotation, root_scale = node_world_of_ancestors(document, ordered[0])
    animation = next((a for a in document.get("animations", []) if a.get("name") == animation_name), None)
    if animation is None:
        names = ", ".join(a.get("name", "?") for a in document.get("animations", []))
        raise SystemExit(f"{path.name}: no animation '{animation_name}'. Animations: {names}")
    tracks: dict[tuple[int, str], tuple[list[float], list[list[float]], str]] = {}
    duration = 0.0
    for channel in animation["channels"]:
        node_index = channel["target"].get("node")
        if node_index not in ordered:
            continue
        sampler = animation["samplers"][channel["sampler"]]
        times = [row[0] for row in read_accessor(document, binary, sampler["input"])]
        values = read_accessor(document, binary, sampler["output"])
        tracks[(ordered.index(node_index), channel["target"]["path"])] = (
            times,
            values,
            sampler.get("interpolation", "LINEAR"),
        )
        duration = max(duration, times[-1])
    frame_count = max(2, round(duration * target_fps) + 1)
    for frame in range(frame_count):
        time = min(duration, frame / target_fps)
        translations = [list(t) for t in take.rest_translation]
        rotations = [list(r) for r in take.rest_rotation]
        for (joint, path_name), (times, values, interpolation) in tracks.items():
            if path_name not in ("translation", "rotation"):
                continue
            upper = next((k for k, t in enumerate(times) if t >= time), len(times) - 1)
            lower = max(0, upper - 1)
            span = times[upper] - times[lower]
            alpha = 0.0 if span <= 1e-9 or interpolation == "STEP" else (time - times[lower]) / span
            alpha = min(1.0, max(0.0, alpha))
            if interpolation == "CUBICSPLINE":
                a, b = values[lower * 3 + 1], values[upper * 3 + 1]
            else:
                a, b = values[lower], values[upper]
            if path_name == "translation":
                translations[joint] = [a[k] + (b[k] - a[k]) * alpha for k in range(3)]
            else:
                rotations[joint] = q_slerp(q_normalize(a), q_normalize(b), alpha)
        take.frame_translation.append(translations)
        take.frame_rotation.append(rotations)
    # The root joint carries the armature transform.
    take.rest_translation[0] = v_add(
        root_position, v_scale(q_rotate(root_rotation, take.rest_translation[0]), root_scale)
    )
    take.rest_rotation[0] = q_normalize(q_multiply(root_rotation, take.rest_rotation[0]))
    for frame in range(len(take.frame_translation)):
        take.frame_translation[frame][0] = v_add(
            root_position, v_scale(q_rotate(root_rotation, take.frame_translation[frame][0]), root_scale)
        )
        take.frame_rotation[frame][0] = q_normalize(q_multiply(root_rotation, take.frame_rotation[frame][0]))
    # Uniform scale applies to every child offset too.
    if abs(root_scale - 1.0) > 1e-6:
        for joint in range(1, len(take.names)):
            take.rest_translation[joint] = v_scale(take.rest_translation[joint], root_scale)
            for frame in range(len(take.frame_translation)):
                take.frame_translation[frame][joint] = v_scale(take.frame_translation[frame][joint], root_scale)
    return take


# ----------------------------------------------------------------------------------------------- humanoid mapping


def side_of(name: str) -> str:
    lower = name.lower().replace("-", "_").replace(".", "_").replace(":", "_")
    if lower.startswith(("left", "l_")) or lower.endswith(("_l", "left")) or "_l_" in lower or "left" in lower:
        return "left"
    if lower.startswith(("right", "r_")) or lower.endswith(("_r", "right")) or "_r_" in lower or "right" in lower:
        return "right"
    return ""


def map_humanoid(take: Take, rest_positions: list[Vector]) -> dict[str, int]:
    """Finds the humanoid bones from the hierarchy. Returns VRM bone name -> joint index."""
    children: list[list[int]] = [[] for _ in take.names]
    for joint, parent in enumerate(take.parents):
        if parent >= 0:
            children[parent].append(joint)
    subtree = [1] * len(take.names)
    for joint in reversed(range(len(take.names))):
        if take.parents[joint] >= 0:
            subtree[take.parents[joint]] += subtree[joint]

    def main_chain(start: int, length: int) -> list[int]:
        """Follows the child with the largest subtree (skips twist and helper leaves)."""
        chain = [start]
        while len(chain) < length and children[chain[-1]]:
            chain.append(max(children[chain[-1]], key=lambda c: (subtree[c], -c)))
        return chain

    hips = -1
    for joint in range(len(take.names)):
        big = [c for c in children[joint] if subtree[c] >= 3]
        sides = {side_of(take.names[c]) for c in big}
        if len(big) >= 3 and {"left", "right"} <= sides:
            hips = joint
            break
    if hips < 0:
        raise SystemExit("no hips joint with two leg chains and a spine was found")
    mapping = {"hips": hips}
    big_children = [c for c in children[hips] if subtree[c] >= 3]
    for side, prefix in (("left", "left"), ("right", "right")):
        leg_root = next(c for c in big_children if side_of(take.names[c]) == side)
        chain = main_chain(leg_root, 4)
        # Some rigs put a hip/pelvis helper above the thigh: skip joints that barely move away from their parent.
        while len(chain) >= 2 and v_length(v_sub(rest_positions[chain[1]], rest_positions[chain[0]])) < 1e-4:
            chain = main_chain(chain[1], 4)
        for vrm_name, joint in zip(("UpperLeg", "LowerLeg", "Foot", "Toes"), chain, strict=False):
            mapping[prefix + vrm_name] = joint
    spine_root = next(c for c in big_children if side_of(take.names[c]) == "")
    spine_chain = [spine_root]
    while True:
        joint = spine_chain[-1]
        big = [c for c in children[joint] if subtree[c] >= 2]
        sides = {side_of(take.names[c]) for c in big}
        if {"left", "right"} <= sides:
            break
        if not children[joint]:
            raise SystemExit("spine chain ended before the shoulders")
        spine_chain.append(max(children[joint], key=lambda c: (subtree[c], -c)))
    branch = spine_chain[-1]
    if len(spine_chain) == 1:
        mapping["upperChest"] = spine_chain[0]
    elif len(spine_chain) == 2:
        mapping["spine"], mapping["upperChest"] = spine_chain
    else:
        mapping["spine"] = spine_chain[0]
        mapping["upperChest"] = spine_chain[-1]
        mapping["chest"] = spine_chain[len(spine_chain) // 2] if len(spine_chain) > 3 else spine_chain[1]
    neck_candidates = [c for c in children[branch] if side_of(take.names[c]) == ""]
    if neck_candidates:
        neck_chain = main_chain(max(neck_candidates, key=lambda c: subtree[c]), 2)
        mapping["neck"] = neck_chain[0]
        if len(neck_chain) > 1:
            mapping["head"] = neck_chain[1]
        # Rigs with two neck joints (neck_01, neck_02, head): a joint named head a few levels down is the head.
        level = [neck_chain[0]]
        for _ in range(3):
            level = [c for j in level for c in children[j]]
            named = [c for c in level if "head" in take.names[c].lower() and children[c]]
            if named:
                mapping["head"] = max(named, key=lambda c: subtree[c])
                break
    for side, prefix in (("left", "left"), ("right", "right")):
        arm_root = max((c for c in children[branch] if side_of(take.names[c]) == side), key=lambda c: subtree[c])
        chain = main_chain(arm_root, 4)
        for vrm_name, joint in zip(("Shoulder", "UpperArm", "LowerArm", "Hand"), chain, strict=False):
            mapping[prefix + vrm_name] = joint
    return mapping


# ----------------------------------------------------------------------------------------------- target mannequin


# Mannequin node of each torso bone, hips to head.
TORSO_NODES = [
    ("spine", "spine_01"),
    ("chest", "spine_02"),
    ("upperChest", "spine_03"),
    ("neck", "neck_01"),
    ("head", "head"),
]


class Mannequin:
    """Rest facts of mpfb2_human.glb the retarget needs."""

    def __init__(self, glb_path: pathlib.Path) -> None:
        document, _ = read_glb(glb_path)
        ordered, parents = glb_skeleton(document)
        names = [document["nodes"][n]["name"] for n in ordered]
        take = Take()
        take.names = names
        take.parents = parents
        take.rest_translation = [list(document["nodes"][n].get("translation", [0.0, 0.0, 0.0])) for n in ordered]
        take.rest_rotation = [q_normalize(list(document["nodes"][n].get("rotation", [0, 0, 0, 1]))) for n in ordered]
        positions, _ = take.world(take.rest_translation, take.rest_rotation)
        index = {name: i for i, name in enumerate(names)}
        self.pelvis_height_m = positions[index["pelvis"]][1]
        self.ankle_height_m = 0.5 * (positions[index["foot_l"]][1] + positions[index["foot_r"]][1])
        self.leg_length_m = self.pelvis_height_m - self.ankle_height_m

        # Leg geometry for ground_feet: pelvis to hip joint, segment lengths, ankle to ball, standing ball height.
        self.hip_offset: dict[str, Vector] = {}
        self.leg_lengths: dict[str, tuple[float, float]] = {}
        self.foot_length: dict[str, float] = {}
        self.ball_height_m: dict[str, float] = {}
        for side, suffix in (("left", "l"), ("right", "r")):
            parts = ("thigh", "calf", "foot", "ball")
            thigh, calf, foot, ball = (positions[index[f"{part}_{suffix}"]] for part in parts)
            self.hip_offset[side] = v_sub(thigh, positions[index["pelvis"]])
            self.leg_lengths[side] = (v_length(v_sub(calf, thigh)), v_length(v_sub(foot, calf)))
            self.foot_length[side] = v_length(v_sub(ball, foot))
            self.ball_height_m[side] = ball[1]

        def direction(a: str, b: str) -> Vector:
            return v_normalize(v_sub(positions[index[b]], positions[index[a]]))

        cos_4deg = math.cos(math.radians(4.0))

        def calibrated(a: str, b: str, ideal: Vector) -> Vector:
            raw = direction(a, b)
            return ideal if v_dot(raw, ideal) < cos_4deg else raw

        # Segment directions of the builder's calibrated T-pose (it swings a segment only when it is > 4 deg off).
        self.segment_direction = {
            ("leftUpperArm", "leftLowerArm"): calibrated("upperarm_l", "lowerarm_l", [1.0, 0.0, 0.0]),
            ("leftLowerArm", "leftHand"): calibrated("lowerarm_l", "hand_l", [1.0, 0.0, 0.0]),
            ("rightUpperArm", "rightLowerArm"): calibrated("upperarm_r", "lowerarm_r", [-1.0, 0.0, 0.0]),
            ("rightLowerArm", "rightHand"): calibrated("lowerarm_r", "hand_r", [-1.0, 0.0, 0.0]),
            ("leftUpperLeg", "leftLowerLeg"): calibrated("thigh_l", "calf_l", [0.0, -1.0, 0.0]),
            ("leftLowerLeg", "leftFoot"): calibrated("calf_l", "foot_l", [0.0, -1.0, 0.0]),
            ("rightUpperLeg", "rightLowerLeg"): calibrated("thigh_r", "calf_r", [0.0, -1.0, 0.0]),
            ("rightLowerLeg", "rightFoot"): calibrated("calf_r", "foot_r", [0.0, -1.0, 0.0]),
        }
        # The builder keeps the torso at its bind pose (spine and neck lean as modelled).
        self.pelvis_to_spine = v_sub(positions[index["spine_01"]], positions[index["pelvis"]])
        self.segment_offset = {
            (a, b): v_sub(positions[index[node_b]], positions[index[node_a]])
            for (a, node_a), (b, node_b) in zip(TORSO_NODES, TORSO_NODES[1:], strict=False)
        }
        # The builder swings thigh and calf onto the T-pose but leaves foot and ball at their bind rotation. The
        # retarget calibrates the source foot in the swung frame and then undoes that swing (FootCorrection), so a
        # source foot lands where the builder's T-pose expects it.
        self.foot_correction: dict[str, Quat] = {}
        for side, suffix in (("left", "l"), ("right", "r")):
            swing = q_identity()
            for a, b in ((f"thigh_{suffix}", f"calf_{suffix}"), (f"calf_{suffix}", f"foot_{suffix}")):
                current = q_rotate(swing, direction(a, b))
                if v_dot(current, [0.0, -1.0, 0.0]) < cos_4deg:
                    swing = q_normalize(q_multiply(q_shortest_arc(current, [0.0, -1.0, 0.0]), swing))
            self.segment_direction[(f"{side}Foot", f"{side}Toes")] = q_rotate(
                swing, direction(f"foot_{suffix}", f"ball_{suffix}")
            )
            self.foot_correction[side] = q_conj(swing)


# ----------------------------------------------------------------------------------------------- retarget


class HumanoidMotion:
    """World-space rotation deltas from the calibrated T-pose and hips positions, facing +Z, per frame."""

    def __init__(self) -> None:
        self.fps = 30.0
        self.deltas: list[dict[str, Quat]] = []
        self.hips: list[Vector] = []  # metres in mannequin scale, ground at y = 0
        self.left_foot: list[Vector] = []  # ankle positions, same frame


def torso_direction(mannequin: Mannequin, parent_bone: str, child_bone: str) -> Vector | None:
    """Mannequin direction from parent_bone to child_bone, which may skip torso bones the source lacks."""
    order = ["spine", "chest", "upperChest", "neck", "head"]
    first, last = order.index(parent_bone), order.index(child_bone)
    total = [0.0, 0.0, 0.0]
    for a, b in zip(order[first:last], order[first + 1 : last + 1], strict=False):
        total = v_add(total, mannequin.segment_offset[(a, b)])
    return v_normalize(total) if v_length(total) > 1e-6 else None


TORSO_SWING_SHARE = {"spine": 0.4, "chest": 0.75}
LEG_PARTS = ("UpperLeg", "LowerLeg", "Foot", "Toes")


def torso_chord(deltas: dict[str, Quat], mannequin: Mannequin) -> Vector:
    """Pelvis to head of the mannequin posed by world rotation deltas (deltas from retarget, before local_deltas)."""
    chord = q_rotate(deltas["hips"], mannequin.pelvis_to_spine)
    torso = ["spine", "chest", "upperChest", "neck", "head"]
    for parent_bone, child_bone in zip(torso, torso[1:], strict=False):
        chord = v_add(chord, q_rotate(deltas[parent_bone], mannequin.segment_offset[(parent_bone, child_bone)]))
    return chord


def match_torso_lean(deltas: dict[str, Quat], source_chord: Vector, mannequin: Mannequin) -> None:
    """Swings the mannequin torso (arms and head with it, legs and pelvis still) so its pelvis-to-head line leans as
    the source's does. The torso is calibrated per segment, and a short source segment with a kink (O3DE: a straight
    spine and a backward neck base) then steers the mannequin's long upper-back segment, which leaned whole takes
    about 8 deg back of the captured actor: off balance over the feet."""
    still = {"hips", *(f"{side}{part}" for side in ("left", "right") for part in LEG_PARTS)}
    target = v_normalize(source_chord)
    for _ in range(4):  # The lower spine takes a share of the swing, so the chord follows it only partly.
        current = v_normalize(torso_chord(deltas, mannequin))
        axis = v_cross(current, target)
        angle = math.atan2(v_length(axis), v_dot(current, target))
        if angle < 1e-4:
            return
        axis = v_normalize(axis)
        for bone, delta in deltas.items():
            if bone not in still:
                swing = q_axis_angle(axis, angle * TORSO_SWING_SHARE.get(bone, 1.0))
                deltas[bone] = q_normalize(q_multiply(swing, delta))


def retarget(take: Take, mannequin: Mannequin, *, match_lean: bool = False) -> HumanoidMotion:
    rest_positions, rest_world = take.world(take.rest_translation, take.rest_rotation)
    mapping = map_humanoid(take, rest_positions)

    # Basis: +Y up (both BVH and glTF), character left on +X.
    left = v_sub(rest_positions[mapping["leftUpperLeg"]], rest_positions[mapping["rightUpperLeg"]])
    head_joint = mapping.get("head", mapping["upperChest"])
    if rest_positions[head_joint][1] <= rest_positions[mapping["hips"]][1]:
        raise SystemExit("source rest pose is not Y-up (head below hips)")
    basis = q_axis_angle([0.0, 1.0, 0.0], -math.atan2(-left[2], left[0])) if v_length(left) > 1e-6 else q_identity()
    if v_dot(q_rotate(basis, left), [1.0, 0.0, 0.0]) < 0.0:
        basis = q_multiply(q_axis_angle([0.0, 1.0, 0.0], math.pi), basis)

    def to_basis_rotation(q: Quat) -> Quat:
        return q_normalize(q_multiply(basis, q))

    rest_world_b = [to_basis_rotation(q) for q in rest_world]
    rest_position_b = [q_rotate(basis, p) for p in rest_positions]

    # T-pose calibration of the source: swing each limb segment onto the mannequin's T-pose direction.
    t_pose = {vrm: rest_world_b[joint] for vrm, joint in mapping.items()}
    for chain in (
        ("leftUpperArm", "leftLowerArm", "leftHand"),
        ("rightUpperArm", "rightLowerArm", "rightHand"),
        ("leftUpperLeg", "leftLowerLeg", "leftFoot", "leftToes"),
        ("rightUpperLeg", "rightLowerLeg", "rightFoot", "rightToes"),
    ):
        swing = q_identity()
        for parent_bone, child_bone in zip(chain, chain[1:], strict=False):
            if parent_bone not in mapping or child_bone not in mapping:
                break
            raw = v_sub(rest_position_b[mapping[child_bone]], rest_position_b[mapping[parent_bone]])
            if v_length(raw) < 1e-6:
                continue
            current = q_rotate(swing, v_normalize(raw))
            swing = q_normalize(
                q_multiply(q_shortest_arc(current, mannequin.segment_direction[(parent_bone, child_bone)]), swing)
            )
            t_pose[parent_bone] = q_normalize(q_multiply(swing, rest_world_b[mapping[parent_bone]]))
            t_pose[child_bone] = q_normalize(q_multiply(swing, rest_world_b[mapping[child_bone]]))

    # Torso: swing each source spine and neck segment onto the mannequin's, so a source rest pose with a straight
    # neck does not tilt the mannequin's forward-leaning neck further (the head keeps the neck's swing).
    torso = [bone for bone in ("spine", "chest", "upperChest", "neck", "head") if bone in mapping]
    swing = q_identity()
    for parent_bone, child_bone in zip(torso, torso[1:], strict=False):
        raw = v_sub(rest_position_b[mapping[child_bone]], rest_position_b[mapping[parent_bone]])
        target = torso_direction(mannequin, parent_bone, child_bone)
        if v_length(raw) < 1e-6 or target is None:
            continue
        current = q_rotate(swing, v_normalize(raw))
        swing = q_normalize(q_multiply(q_shortest_arc(current, target), swing))
        t_pose[parent_bone] = q_normalize(q_multiply(swing, rest_world_b[mapping[parent_bone]]))
        t_pose[child_bone] = q_normalize(q_multiply(swing, rest_world_b[mapping[child_bone]]))

    for side in ("left", "right"):
        for bone in (f"{side}Foot", f"{side}Toes"):
            if bone in t_pose:
                t_pose[bone] = q_normalize(q_multiply(mannequin.foot_correction[side], t_pose[bone]))

    # Scale: source leg length -> mannequin leg length.
    source_leg = 0.5 * (
        (rest_position_b[mapping["hips"]][1] - rest_position_b[mapping["leftFoot"]][1])
        + (rest_position_b[mapping["hips"]][1] - rest_position_b[mapping["rightFoot"]][1])
    )
    scale = mannequin.leg_length_m / source_leg

    motion = HumanoidMotion()
    motion.fps = take.fps
    ankle_heights: list[float] = []
    for frame in range(len(take.frame_rotation)):
        positions, world = take.world(take.frame_translation[frame], take.frame_rotation[frame])
        deltas = {}
        for vrm, joint in mapping.items():
            deltas[vrm] = q_normalize(q_multiply(to_basis_rotation(world[joint]), q_conj(t_pose[vrm])))
        if match_lean and all(bone in mapping for bone in ("spine", "chest", "upperChest", "neck", "head")):
            source_chord = q_rotate(basis, v_sub(positions[mapping["head"]], positions[mapping["hips"]]))
            match_torso_lean(deltas, source_chord, mannequin)
        motion.deltas.append(deltas)
        motion.hips.append(v_scale(q_rotate(basis, positions[mapping["hips"]]), scale))
        motion.left_foot.append(v_scale(q_rotate(basis, positions[mapping["leftFoot"]]), scale))
        ankle_heights.append(
            min(q_rotate(basis, positions[mapping["leftFoot"]])[1], q_rotate(basis, positions[mapping["rightFoot"]])[1])
            * scale
        )
    # Ground: planted ankles of the take sit at the mannequin's rest ankle height.
    planted = sorted(ankle_heights)[max(0, len(ankle_heights) // 20)]
    lift = mannequin.ankle_height_m - planted
    for hips in motion.hips:
        hips[1] += lift
    return motion


def local_deltas(deltas: dict[str, Quat]) -> dict[str, Quat]:
    """World deltas -> deltas local to the humanoid parent (bones the source lacks inherit their parent's)."""
    full: dict[str, Quat] = {}
    for bone in HUMANOID_ORDER:
        parent = HUMANOID_PARENT[bone]
        full[bone] = deltas.get(bone, full[parent] if parent else q_identity())
    result = {}
    for bone in HUMANOID_ORDER:
        parent = HUMANOID_PARENT[bone]
        result[bone] = q_normalize(q_multiply(q_conj(full[parent]), full[bone])) if parent else full[bone]
    return result


SMOOTHED_LIMB_BONES = (
    "neck",
    "head",
    "leftShoulder",
    "leftUpperArm",
    "leftLowerArm",
    "leftHand",
    "rightShoulder",
    "rightUpperArm",
    "rightLowerArm",
    "rightHand",
)


def smooth_arms_and_head(motion: HumanoidMotion, cutoff_hz: float) -> None:
    """Zero-phase Gaussian low-pass (-3 dB at cutoff_hz) of the arm and head rotations, local to their parents: a
    take whose arms flick between swings settles into smooth swings. Spine, pelvis and legs (the motion matching
    features and the balance over the feet) are untouched; fingers keep their pose on the hand."""
    sigma = 0.1325 / cutoff_hz * motion.fps
    radius = max(1, math.ceil(3.0 * sigma))
    kernel = [math.exp(-0.5 * (k / sigma) ** 2) for k in range(-radius, radius + 1)]
    locals_ = [local_deltas(d) for d in motion.deltas]
    count = len(locals_)
    for bone in SMOOTHED_LIMB_BONES:
        series = [frame[bone] for frame in locals_]
        for index in range(1, count):  # One hemisphere, so averaging components does not cancel.
            if sum(a * b for a, b in zip(series[index], series[index - 1], strict=True)) < 0.0:
                series[index] = [-c for c in series[index]]
        for index in range(count):
            total = [0.0, 0.0, 0.0, 0.0]
            for offset, weight in zip(range(-radius, radius + 1), kernel, strict=True):
                sample = series[min(count - 1, max(0, index + offset))]
                total = [t + weight * c for t, c in zip(total, sample, strict=True)]
            locals_[index][bone] = q_normalize(total)
    for frame, local in zip(motion.deltas, locals_, strict=True):
        world: dict[str, Quat] = {}
        for bone in HUMANOID_ORDER:
            parent = HUMANOID_PARENT[bone]
            world[bone] = q_normalize(q_multiply(world[parent], local[bone])) if parent else local[bone]
        for bone in SMOOTHED_LIMB_BONES:
            if bone in frame:
                frame[bone] = world[bone]


def turn_motion(motion: HumanoidMotion, yaw_rad: float) -> None:
    turn = q_axis_angle([0.0, 1.0, 0.0], yaw_rad)
    for frame in range(len(motion.deltas)):
        motion.deltas[frame] = {k: q_normalize(q_multiply(turn, q)) for k, q in motion.deltas[frame].items()}
        motion.hips[frame] = q_rotate(turn, motion.hips[frame])
        motion.left_foot[frame] = q_rotate(turn, motion.left_foot[frame])


def raise_torso(motion: HumanoidMotion, angle_rad: float) -> None:
    """Leans the torso of a +Z-facing motion back by angle_rad, spread over the spine; arms follow, legs stay."""
    if angle_rad == 0.0:
        return
    share = {"spine": 0.4, "chest": 0.75, "neck": 0.6, "head": 0.25}
    still = {"hips", *(f"{side}{part}" for side in ("left", "right") for part in LEG_PARTS)}
    for deltas in motion.deltas:
        for bone, delta in deltas.items():
            if bone not in still:
                lean_back = q_axis_angle([1.0, 0.0, 0.0], -angle_rad * share.get(bone, 1.0))
                deltas[bone] = q_normalize(q_multiply(lean_back, delta))


def lean_forward(motion: HumanoidMotion, base_deg: float, per_mps_deg: float) -> None:
    """Leans the torso forward by base_deg plus per_mps_deg per m/s of the hips' planar speed (counted up to 5 m/s),
    about the axis across the hips' facing, spread over the spine like raise_torso; arms follow, legs stay."""
    share = {"spine": 0.4, "chest": 0.75, "neck": 0.6, "head": 0.25}
    still = {"hips", *(f"{side}{part}" for side in ("left", "right") for part in LEG_PARTS)}
    count = len(motion.deltas)
    for frame in range(count):
        first, last = max(0, frame - 2), min(count - 1, frame + 2)
        step_x = motion.hips[last][0] - motion.hips[first][0]
        step_z = motion.hips[last][2] - motion.hips[first][2]
        speed_mps = math.hypot(step_x, step_z) * motion.fps / max(1, last - first)
        facing = q_rotate(motion.deltas[frame]["hips"], [0.0, 0.0, 1.0])
        facing = v_normalize([facing[0], 0.0, facing[2]])
        angle_rad = math.radians(base_deg + per_mps_deg * min(speed_mps, 5.0))
        axis = v_normalize(v_cross([0.0, 1.0, 0.0], facing))
        for bone, delta in motion.deltas[frame].items():
            if bone not in still:
                motion.deltas[frame][bone] = q_normalize(
                    q_multiply(q_axis_angle(axis, angle_rad * share.get(bone, 1.0)), delta)
                )


Leg = tuple[Vector, Vector, Vector, Vector, list[Quat]]


def leg_segments(hips: Vector, pose: dict[str, Quat], mannequin: Mannequin, side: str) -> Leg:
    """Hip joint position, thigh, shin and foot vectors, and the world rotations of the three segments."""
    upper, lower, foot = (f"{side}{part}" for part in ("UpperLeg", "LowerLeg", "Foot"))
    upper_world = q_multiply(pose["hips"], pose[upper])
    lower_world = q_multiply(upper_world, pose[lower])
    foot_world = q_multiply(lower_world, pose[foot])
    upper_length, lower_length = mannequin.leg_lengths[side]
    # The foot's delta applies to its bind direction (see foot_correction).
    bind_foot = q_rotate(mannequin.foot_correction[side], mannequin.segment_direction[(foot, f"{side}Toes")])
    return (
        v_add(hips, q_rotate(pose["hips"], mannequin.hip_offset[side])),
        v_scale(q_rotate(upper_world, mannequin.segment_direction[(upper, lower)]), upper_length),
        v_scale(q_rotate(lower_world, mannequin.segment_direction[(lower, foot)]), lower_length),
        v_scale(q_rotate(foot_world, bind_foot), mannequin.foot_length[side]),
        [upper_world, lower_world, foot_world],
    )


def ground_feet(
    hips: list[Vector], locals_: list[dict[str, Quat]], mannequin: Mannequin, fps: float, velocity: Vector
) -> None:
    """Keeps the balls of the feet of an in-place loop above the ground (a swinging foot a little higher), by bending
    the legs."""
    softness_m = 0.004
    swing_clearance_m = 0.035
    swing_speed_mps = 4.0

    span = len(hips) - 1
    for side in ("left", "right"):
        balls = []
        for frame in range(span):
            hip, thigh, shin, foot_vector, _ = leg_segments(hips[frame], locals_[frame], mannequin, side)
            balls.append(v_add(v_add(hip, thigh), v_add(shin, foot_vector)))
        for frame in range(span + 1):
            before, after = balls[(frame - 1) % span], balls[(frame + 1) % span]
            moved = v_add(v_scale(v_sub(after, before), 0.5 * fps), velocity)
            swing = min(1.0, math.hypot(moved[0], moved[2]) / swing_speed_mps)
            clearance = swing_clearance_m * swing * swing * (3.0 - 2.0 * swing)
            sink = mannequin.ball_height_m[side] + clearance - balls[frame % span][1]
            if sink > -8.0 * softness_m:
                lift = softness_m * math.log1p(math.exp(sink / softness_m))
                leg = leg_segments(hips[frame], locals_[frame], mannequin, side)
                move_ankle(locals_[frame], side, leg, [0.0, lift, 0.0])


def move_ankle(pose: dict[str, Quat], side: str, leg: Leg, offset: Vector) -> None:
    """Two-bone IK that moves one ankle, keeping the knee's side and the foot's world rotation."""
    _, thigh, shin, _, (upper_world, lower_world, foot_world) = leg
    upper_length, lower_length = v_length(thigh), v_length(shin)
    to_ankle = v_add(v_add(thigh, shin), offset)
    distance = min(v_length(to_ankle), (upper_length + lower_length) * 0.9995)
    direction = v_normalize(to_ankle)
    knee_side = v_normalize(v_sub(thigh, v_scale(direction, v_dot(thigh, direction))))
    along = (upper_length**2 - lower_length**2 + distance**2) / (2.0 * distance)
    out = math.sqrt(max(0.0, upper_length**2 - along**2))
    new_thigh = v_add(v_scale(direction, along), v_scale(knee_side, out))
    new_shin = v_sub(v_scale(direction, distance), new_thigh)
    upper_world = q_normalize(q_multiply(q_shortest_arc(v_normalize(thigh), v_normalize(new_thigh)), upper_world))
    lower_world = q_normalize(q_multiply(q_shortest_arc(v_normalize(shin), v_normalize(new_shin)), lower_world))
    pose[f"{side}UpperLeg"] = q_normalize(q_multiply(q_conj(pose["hips"]), upper_world))
    pose[f"{side}LowerLeg"] = q_normalize(q_multiply(q_conj(upper_world), lower_world))
    pose[f"{side}Foot"] = q_normalize(q_multiply(q_conj(lower_world), foot_world))


def stand_leg(
    pose: dict[str, Quat], side: str, hip: Vector, ankle: Vector, yaw_rad: float, mannequin: Mannequin
) -> None:
    """Rebuilds a standing leg from hip to ankle: knee, shin and flat foot all face yaw_rad. A nearly straight captured
    leg has no reliable knee direction, and bending it along the captured one can fold the knee sideways."""
    upper, lower, foot = (f"{side}{part}" for part in ("UpperLeg", "LowerLeg", "Foot"))
    upper_length, lower_length = mannequin.leg_lengths[side]
    turn = q_axis_angle([0.0, 1.0, 0.0], yaw_rad)
    to_ankle = v_sub(ankle, hip)
    distance = min(v_length(to_ankle), (upper_length + lower_length) * 0.9995)
    direction = v_normalize(to_ankle)
    forward = q_rotate(turn, [0.0, 0.0, 1.0])
    knee_side = v_normalize(v_sub(forward, v_scale(direction, v_dot(forward, direction))))
    along = (upper_length**2 - lower_length**2 + distance**2) / (2.0 * distance)
    out = math.sqrt(max(0.0, upper_length**2 - along**2))
    thigh = v_add(v_scale(direction, along), v_scale(knee_side, out))
    shin = v_sub(v_scale(direction, distance), thigh)

    def facing(segment: tuple[str, str], target: Vector) -> Quat:
        return q_normalize(
            q_multiply(q_shortest_arc(q_rotate(turn, mannequin.segment_direction[segment]), target), turn)
        )

    upper_world = facing((upper, lower), v_normalize(thigh))
    lower_world = facing((lower, foot), v_normalize(shin))
    pose[upper] = q_normalize(q_multiply(q_conj(pose["hips"]), upper_world))
    pose[lower] = q_normalize(q_multiply(q_conj(upper_world), lower_world))
    pose[foot] = q_normalize(q_multiply(q_conj(lower_world), turn))


def relax_stance(hips: list[Vector], locals_: list[dict[str, Quat]], mannequin: Mannequin, fps: float) -> None:
    """Turns a stiff standing loop (straight knees and elbows, even weight) into a relaxed one: weight on the left leg,
    right knee soft with that foot a little ahead and turned out, loose elbows, visible breathing."""
    hip_shift_m, hip_sway_m, hip_drop_m = 0.028, 0.008, 0.005
    right_foot_offset = [-0.015, 0.0, 0.06]
    foot_yaw_rad = {"left": math.radians(7.0), "right": math.radians(-12.0)}
    pelvis_tilt_rad = math.radians(3.0)
    palm_back_rad = math.radians(15.0)
    breath_sec = 4.0
    x_axis, z_axis = [1.0, 0.0, 0.0], [0.0, 0.0, 1.0]

    span = len(hips) - 1
    breaths = max(1, round(span / fps / breath_sec))
    for frame, pose in enumerate(locals_):
        cycle = 2.0 * math.pi * frame / span
        breath = 0.5 - 0.5 * math.cos(breaths * cycle)
        ankles = {}
        for side in ("left", "right"):
            hip, thigh, shin, _, _ = leg_segments(hips[frame], pose, mannequin, side)
            ankles[side] = v_add(hip, v_add(thigh, shin))

        # Pelvis over the left leg, right side lower; the spine bends back up and tips the shoulders the other way.
        tilt = q_axis_angle(z_axis, pelvis_tilt_rad)
        pose["hips"] = q_normalize(q_multiply(tilt, pose["hips"]))
        pose["spine"] = q_normalize(q_multiply(q_axis_angle(z_axis, -0.8 * pelvis_tilt_rad), pose["spine"]))
        pose["chest"] = q_normalize(q_multiply(q_axis_angle(z_axis, -0.6 * pelvis_tilt_rad), pose["chest"]))
        pose["neck"] = q_normalize(q_multiply(q_axis_angle(z_axis, 0.4 * pelvis_tilt_rad), pose["neck"]))
        sway = hip_shift_m + hip_sway_m * math.sin(cycle)
        hips[frame] = v_add(hips[frame], [sway, -hip_drop_m, 0.0])
        for side in ("left", "right"):
            hip = leg_segments(hips[frame], pose, mannequin, side)[0]
            target = v_add(ankles[side], right_foot_offset) if side == "right" else ankles[side]
            stand_leg(pose, side, hip, target, foot_yaw_rad[side], mannequin)

        # Breathing in lifts the chest and shoulders; the head stays level.
        lift = math.radians(2.2) * breath
        pose["chest"] = q_normalize(q_multiply(q_axis_angle(x_axis, -lift), pose["chest"]))
        pose["neck"] = q_normalize(q_multiply(q_axis_angle(x_axis, 0.8 * lift), pose["neck"]))
        for side, sign in (("left", 1.0), ("right", -1.0)):
            shrug = q_axis_angle(z_axis, sign * math.radians(3.0 + 2.5 * breath))
            pose[f"{side}Shoulder"] = q_normalize(q_multiply(shrug, pose[f"{side}Shoulder"]))
            world = q_identity()
            for bone in ("hips", "spine", "chest", "upperChest", f"{side}Shoulder"):
                world = q_multiply(world, pose[bone])
            # Upper arm a little back and off the body, forearm hanging forward from it (world axes).
            upper = q_multiply(world, pose[f"{side}UpperArm"])
            lower = q_multiply(upper, pose[f"{side}LowerArm"])
            hand = q_multiply(lower, pose[f"{side}Hand"])
            swing = q_multiply(q_axis_angle(z_axis, sign * math.radians(2.0)), q_axis_angle(x_axis, math.radians(5.0)))
            bend = q_multiply(q_axis_angle(x_axis, -math.radians(13.0)), swing)
            upper, lower, hand = q_multiply(swing, upper), q_multiply(bend, lower), q_multiply(bend, hand)
            # Forearm turned so both palms face the thighs, a little back (captures leave them anywhere from 20 to
            # 50 degrees back, unevenly). Across the T-pose palm, index to little finger points back (-Z).
            axis = q_rotate(lower, mannequin.segment_direction[(f"{side}LowerArm", f"{side}Hand")])
            across = q_rotate(hand, [0.0, 0.0, -1.0])
            wanted = [sign * math.sin(palm_back_rad), 0.0, -math.cos(palm_back_rad)]
            across = v_normalize(v_sub(across, v_scale(axis, v_dot(across, axis))))
            wanted = v_normalize(v_sub(wanted, v_scale(axis, v_dot(wanted, axis))))
            twist = q_axis_angle(axis, math.atan2(v_dot(axis, v_cross(across, wanted)), v_dot(across, wanted)))
            lower, hand = q_multiply(twist, lower), q_multiply(twist, hand)
            pose[f"{side}UpperArm"] = q_normalize(q_multiply(q_conj(world), upper))
            pose[f"{side}LowerArm"] = q_normalize(q_multiply(q_conj(upper), lower))
            pose[f"{side}Hand"] = q_normalize(q_multiply(q_conj(lower), hand))


def unwrapped_yaws(motion: HumanoidMotion) -> list[float]:
    yaws: list[float] = []
    for deltas in motion.deltas:
        yaw = q_yaw_of(deltas["hips"])
        if yaws:
            while yaw - yaws[-1] > math.pi:
                yaw -= 2.0 * math.pi
            while yaw - yaws[-1] < -math.pi:
                yaw += 2.0 * math.pi
        yaws.append(yaw)
    return yaws


def pose_distance(a: dict[str, Quat], b: dict[str, Quat]) -> float:
    total = 0.0
    for bone in (
        "leftUpperLeg",
        "leftLowerLeg",
        "leftFoot",
        "rightUpperLeg",
        "rightLowerLeg",
        "rightFoot",
        "leftUpperArm",
        "rightUpperArm",
        "spine",
    ):
        total += q_angle_between(a[bone], b[bone]) ** 2
    return total


def find_loop(
    motion: HumanoidMotion,
    min_sec: float,
    max_sec: float,
    max_turn_deg: float,
    window: tuple[float, float] | None,
    travel: list[float] | None = None,
    min_speed_mps: float = 0.0,
) -> tuple[int, int]:
    """Start and end frame of the best loop: similar poses and velocities, little turning, steady speed.

    min_speed_mps skips loops slower than that (a take whose actor speeds up and slows down)."""
    frame_count = len(motion.deltas)
    fps = motion.fps
    locals_ = [local_deltas(d) for d in motion.deltas]
    yaws = unwrapped_yaws(motion)
    first = 1
    last = frame_count - 2
    if window is not None:
        first = max(first, int(window[0] * fps))
        last = min(last, int(window[1] * fps))
    min_length = max(2, int(min_sec * fps))
    max_length = int(max_sec * fps)

    def speed_at(frame: int) -> float:
        d = v_sub(motion.hips[frame + 1], motion.hips[frame - 1])
        return math.hypot(d[0], d[2]) * fps * 0.5

    best = (float("inf"), -1, -1)
    for start in range(first, last - min_length):
        for end in range(start + min_length, min(last, start + max_length) + 1):
            turn = max(yaws[start : end + 1]) - min(yaws[start : end + 1])
            if math.degrees(turn) > max_turn_deg:
                break
            if min_speed_mps > 0.0:
                moved = v_sub(motion.hips[end], motion.hips[start])
                if math.hypot(moved[0], moved[2]) * fps / (end - start) < min_speed_mps:
                    continue
            if travel is not None:
                # Travel direction in the character's facing frame (+Z forward, +X left) must match the spec.
                yaw = 0.5 * (yaws[start] + yaws[end])
                moved = v_sub(motion.hips[end], motion.hips[start])
                local = q_rotate(q_axis_angle([0.0, 1.0, 0.0], -yaw), moved)
                planar = math.hypot(local[0], local[2])
                if planar < 1e-3 or (local[0] * travel[0] + local[2] * travel[1]) / planar < 0.9:
                    continue
            cost = pose_distance(locals_[start], locals_[end])
            cost += pose_distance(locals_[start + 1], locals_[end + 1])
            cost += 4.0 * (speed_at(start) - speed_at(end)) ** 2
            cost += 20.0 * (motion.hips[start][1] - motion.hips[end][1]) ** 2
            if cost < best[0]:
                best = (cost, start, end)
    if best[1] < 0:
        raise ValueError("no loop matches the spec (window, length, turn, travel and speed limits)")
    return best[1], best[2]


def build_clip(motion: HumanoidMotion, clip_source: dict, mannequin: Mannequin) -> dict:
    loop = clip_source.get("loop", True)
    if loop and clip_source.get("find_loop", True):
        start, end = find_loop(
            motion,
            clip_source.get("min_loop_sec", 0.7),
            clip_source.get("max_loop_sec", 1.6),
            clip_source.get("max_turn_deg", 12.0),
            tuple(clip_source["window_sec"]) if "window_sec" in clip_source else None,
            clip_source.get("travel"),
            clip_source.get("min_speed_mps", 0.0),
        )
    else:
        window = clip_source.get("window_sec", [0.0, (len(motion.deltas) - 1) / motion.fps])
        start = max(0, int(round(window[0] * motion.fps)))
        end = min(len(motion.deltas) - 1, int(round(window[1] * motion.fps)))
    frames = range(start, end + 1)
    yaws = unwrapped_yaws(motion)
    mean_yaw = sum(yaws[f] for f in frames) / len(frames)
    turn_motion(motion, -mean_yaw + math.radians(clip_source.get("face_yaw_deg", 0.0)))
    raise_torso(motion, math.radians(clip_source.get("raise_torso_deg", 0.0)))
    hips = [list(motion.hips[f]) for f in frames]
    locals_ = [local_deltas(motion.deltas[f]) for f in frames]
    span = len(hips) - 1
    travel = v_sub(hips[-1], hips[0])
    duration = span / motion.fps
    velocity = [travel[0] / duration, 0.0, travel[2] / duration] if duration > 0.0 else [0.0, 0.0, 0.0]
    origin = [hips[0][0], 0.0, hips[0][2]]
    in_place = clip_source.get("in_place", True)
    for k in range(len(hips)):
        alpha = k / span if span > 0 else 0.0
        if in_place:
            # Remove the straight-line travel and the start offset; keep the sway around it.
            hips[k][0] -= origin[0] + travel[0] * alpha
            hips[k][2] -= origin[2] + travel[2] * alpha
        else:
            hips[k][0] -= origin[0]
            hips[k][2] -= origin[2]
    if loop and span > 0:
        # Spread the seam residual over the clip so the last frame equals the first.
        residual = {bone: q_log(q_multiply(locals_[-1][bone], q_conj(locals_[0][bone]))) for bone in HUMANOID_ORDER}
        height_residual = hips[-1][1] - hips[0][1]
        for k in range(len(hips)):
            alpha = k / span
            for bone in HUMANOID_ORDER:
                locals_[k][bone] = q_normalize(
                    q_multiply(q_exponential(v_scale(residual[bone], -alpha)), locals_[k][bone])
                )
            hips[k][1] -= height_residual * alpha
        if in_place:
            hips[-1] = list(hips[0])
    if loop and clip_source.get("align_gait", clip_source.get("find_loop", True)) and span > 1:
        # Start every locomotion loop at the same gait event (left foot furthest along the travel direction), so
        # clips blended with a shared phase keep their legs in step. The loop is closed, so rotating it is seamless.
        travel_direction = clip_source.get("travel", [0.0, 1.0])
        yaws_now = unwrapped_yaws(motion)

        def reach(k: int) -> float:
            frame = start + k
            offset = v_sub(motion.left_foot[frame], motion.hips[frame])
            local = q_rotate(q_axis_angle([0.0, 1.0, 0.0], -yaws_now[frame]), offset)
            return local[0] * travel_direction[0] + local[2] * travel_direction[1]

        strike = max(range(span), key=reach)
        hips = hips[strike:span] + hips[:strike] + [list(hips[strike])]
        locals_ = locals_[strike:span] + locals_[:strike] + [dict(locals_[strike])]
    if "hips_offset_m" in clip_source:
        # Sources whose feet are shaped differently walk a little above the ground: lower the whole take (meters on
        # the mannequin, before the hips are normalized).
        for frame in hips:
            frame[1] += clip_source["hips_offset_m"]
    if clip_source.get("ground_feet", False):
        ground_feet(hips, locals_, mannequin, motion.fps, velocity)
    if clip_source.get("relax_stance", False):
        relax_stance(hips, locals_, mannequin, motion.fps)
    to_normalized = STANDING_HIPS_NORMALIZED / mannequin.pelvis_height_m
    frames_out = []
    for k in range(len(hips)):
        frames_out.append(
            {
                "hips": [round(v * to_normalized, 5) for v in hips[k]],
                "rotations": {bone: [round(c, 5) for c in locals_[k][bone]] for bone in HUMANOID_ORDER},
            }
        )
    return {
        "name": clip_source["name"],
        "source": clip_source["source_label"],
        "license": clip_source["license"],
        "fps": motion.fps,
        "loop": loop,
        "speed_mps": round(math.hypot(velocity[0], velocity[2]), 4),
        "velocity_mps": [round(velocity[0], 4), round(velocity[2], 4)],
        "frames": frames_out,
    }


def repeat_loop(clip: dict, duration_sec: float, mannequin: Mannequin) -> dict:
    """A looping in-place clip played over and over for about duration_sec (at least twice) as one take that travels at
    the clip's velocity: a motion matching database searches takes, and a short loop alone has too few frames."""
    # Clip hips are in units of the standing hips height (build_clip), the velocity in meters.
    to_normalized = STANDING_HIPS_NORMALIZED / mannequin.pelvis_height_m
    cycle = clip["frames"]
    cycle_frames = len(cycle) - 1
    repeats = max(2, round(duration_sec * clip["fps"] / cycle_frames))
    frames = []
    for repeat in range(repeats):
        for frame in cycle[:-1] if repeat < repeats - 1 else cycle:
            travel = to_normalized * len(frames) / clip["fps"]
            hips = list(frame["hips"])
            hips[0] = round(hips[0] + clip["velocity_mps"][0] * travel, 5)
            hips[2] = round(hips[2] + clip["velocity_mps"][1] * travel, 5)
            frames.append({**frame, "hips": hips})
    return {**clip, "loop": False, "frames": frames}


def mirror_clip(clip: dict) -> dict:
    """Left-right mirror (across the character's X axis) of a built clip, named <name>Mirror.

    The rotations are deltas from the mannequin's symmetric T-pose in world axes, so mirroring a bone is reflecting
    its delta across X ((x, y, z, w) -> (x, -y, -z, w)) and swapping it with its left/right twin."""

    def twin(bone: str) -> str:
        if bone.startswith("left"):
            return "right" + bone[4:]
        if bone.startswith("right"):
            return "left" + bone[5:]
        return bone

    frames = []
    for frame in clip["frames"]:
        hips = frame["hips"]
        rotations = frame["rotations"]
        frames.append(
            {
                "hips": [round(-hips[0], 5) + 0.0, hips[1], hips[2]],
                "rotations": {
                    bone: [q[0], round(-q[1], 5) + 0.0, round(-q[2], 5) + 0.0, q[3]]
                    for bone in HUMANOID_ORDER
                    for q in [rotations[twin(bone)]]
                },
            }
        )
    velocity = clip["velocity_mps"]
    return {
        **clip,
        "name": clip["name"] + "Mirror",
        "source": clip["source"] + ", mirrored left-right",
        "velocity_mps": [round(-velocity[0], 4) + 0.0, velocity[1]],
        "frames": frames,
    }


def load_take(entry: dict, base_directory: pathlib.Path, fps: float) -> Take:
    path = base_directory / entry["file"]
    if path.suffix.lower() == ".bvh":
        return read_bvh(path, fps)
    if path.suffix.lower() == ".amc":
        return read_asf_amc(base_directory / entry["skeleton"], path, entry["source_fps"], fps)
    return read_glb_take(path, entry["animation"], fps)


def main() -> None:
    repo_root = pathlib.Path(__file__).resolve().parent.parent
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(repo_root / "scripts"))
    from downloads_directory import downloads_directory  # noqa: PLC0415

    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--spec", type=pathlib.Path, default=repo_root / "scripts" / "humanoid_clip_sources.json")
    parser.add_argument("--downloads", type=pathlib.Path, default=downloads_directory())
    parser.add_argument("--out", type=pathlib.Path, default=repo_root / "content" / "models" / "mpfb2_human" / "clips")
    parser.add_argument("--only", nargs="*", default=None, help="clip names to convert (default: all)")
    parser.add_argument("--list", action="store_true", help="print the source skeleton mapping and animations")
    args = parser.parse_args()

    clip_source = json.loads(args.spec.read_text(encoding="utf-8"))
    mannequin = Mannequin(repo_root / "content" / "models" / "mpfb2_human" / "mpfb2_human.glb")
    args.out.mkdir(parents=True, exist_ok=True)
    for entry in clip_source["clips"]:
        if args.only and entry["name"] not in args.only:
            continue
        take = load_take(entry, args.downloads, entry.get("fps", 30.0))
        if args.list:
            rest_positions, _ = take.world(take.rest_translation, take.rest_rotation)
            mapping = map_humanoid(take, rest_positions)
            print(entry["name"], {k: take.names[v] for k, v in mapping.items()})
            continue
        motion = retarget(take, mannequin, match_lean=entry.get("match_torso_lean", False))
        if "smooth_arms_hz" in entry:
            smooth_arms_and_head(motion, entry["smooth_arms_hz"])
        if "lean_forward_deg" in entry:
            lean_forward(motion, *entry["lean_forward_deg"])
        clip = build_clip(motion, entry, mannequin)
        if "repeat_sec" in entry:
            clip = repeat_loop(clip, entry["repeat_sec"], mannequin)
        clips = [clip, mirror_clip(clip)] if entry.get("mirror", False) else [clip]
        for built in clips:
            # Stored gzip-compressed: the motion matching takes are several MB of JSON each.
            text = json.dumps(built, separators=(",", ":")) + "\n"
            out_path = args.out / f"{built['name']}.json.gz"
            out_path.write_bytes(gzip.compress(text.encode("utf-8"), mtime=0))
            print(
                f"[retarget] {built['name']}: {len(built['frames'])} frames @ {built['fps']:.0f} fps, "
                f"speed {built['speed_mps']:.2f} m/s -> {out_path.relative_to(repo_root)}"
            )
    sys.stdout.flush()


if __name__ == "__main__":
    main()
