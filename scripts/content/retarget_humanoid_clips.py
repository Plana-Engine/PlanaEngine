#!/usr/bin/env python3
"""Retargets motion capture (BVH) and glTF/GLB humanoid clips onto the standard mannequin's humanoid bones.

The result is one gzip-compressed JSON file per clip in scripts/content/mpfb2_human_clips/, which
scripts/content/generate_mpfb2_human.py bakes into mpfb2_human.glb in place of its procedural clips. Each frame holds
the hips position (in the builder's normalized space: standing hips at 0.94) and, per VRM humanoid bone, the rotation
relative to the T-pose, local to the humanoid parent bone (the builder's pose function format).

How the source is read:
- Humanoid bones are found from the joint hierarchy (hips = first joint with two leg chains and a spine chain;
  left/right from the joint names), so any BVH or glTF skeleton works without a name table.
- The source rest pose is turned into a T-pose the same way the builder calibrates the mannequin (arms along +-X,
  legs along -Y, feet along the mannequin's foot direction; spine and neck segments along the mannequin's bind
  torso), so A-pose and T-pose rigs both work.
- Standing pose: an entry with "standing_file" (a BVH of the same skeleton) takes the first frame of that file as the
  rest pose (rigs whose own rest pose is bent: ACCAD).
- Torso lean: an entry with "match_torso_lean": true swings the torso each frame so the mannequin's pelvis-to-head
  line leans as the source's does (rigs whose spine joints sit where the mannequin's do not: O3DE).
- Straight neck: an entry with "straight_neck": true keeps the mannequin's own neck and head pose for the source's rest
  pose (rigs whose neck joints stand upright above each other in a standing actor: CMU). Turned onto the mannequin's
  forward-leaning neck like the other segments, their neck bends back by that lean and the head looks up. A take whose
  neck comes out bent back stops the conversion until its entry says true or false.
- Arm smoothing: an entry with "smooth_arms_hz" low-passes the arm and head rotations at that cutoff (takes whose arms
  flick between swings: O3DE); pelvis, spine and legs are untouched.
- The character is turned to face +Z with its left side on +X (glTF's convention; the cooker turns every model to the
  engine's -Z forward).
- Loops: a looping clip is cut from a long take at the two most similar frames about one gait cycle apart, its
  root drift is removed (in place), and the seam residual is spread over the clip so it loops exactly.
- Jump phases: "hold_hips_height_from_sec" (takeoff) and "hips_height_line" (air) take out the hips rise, which the
  character controller's jump arc already makes.
- Getting up: an entry with "rest_on_ground": true puts the lowest part of the body on the ground in every frame.
- Speed: an entry with "speed" plays the take that many times as fast.
- Mirror: a spec entry with "mirror": true also writes <name>Mirror, the clip mirrored left-right (motion matching
  takes, so turns and strides exist both ways).

Usage (raw downloads stay in the gitignored downloads/ folder at the repository root):
  python scripts/content/retarget_humanoid_clips.py --spec scripts/content/humanoid_clip_sources.json
Only the standard library is used.
"""

from __future__ import annotations

import argparse
import bisect
import dataclasses
import gzip
import itertools
import json
import math
import pathlib
import struct
import sys
from collections.abc import Callable

Quat = list[float]  # [x, y, z, w]
Vector = list[float]

STANDING_HIPS_NORMALIZED = 0.94
# Walking and running takes converted right come out below 0 (the neck a little ahead of the chest) or, for a sprinter
# leaning far forward, up to 20 with "straight_neck": true; CMU takes without it come out at 20 to 48.
MAX_NECK_BENT_BACK_DEG = 12.0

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
TORSO_BONES = ("spine", "chest", "upperChest", "neck", "head")
LEG_PARTS = ("UpperLeg", "LowerLeg", "Foot", "Toes")
ARM_PARTS = ("Shoulder", "UpperArm", "LowerArm", "Hand")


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

    def add_joint(self, name: str, parent: int, offset: Vector) -> int:
        self.names.append(name)
        self.parents.append(parent)
        self.rest_translation.append(offset)
        self.rest_rotation.append(q_identity())
        return len(self.names) - 1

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


def read_bvh_hierarchy(tokens: list[str], take: Take) -> tuple[list[list[str]], int]:
    """Adds the joints to take. Returns each joint's channel names and the index of the token after MOTION."""
    end_site = -2
    channels: list[list[str]] = []
    open_blocks: list[int] = []  # the joint of every open brace, or end_site
    next_block = end_site
    index = 0
    while index < len(tokens):
        token = tokens[index]
        index += 1
        if token in ("ROOT", "JOINT"):
            next_block = take.add_joint(tokens[index], open_blocks[-1] if open_blocks else -1, [0.0, 0.0, 0.0])
            channels.append([])
            index += 1
        elif token == "End":  # End Site: only the length of the last segment, no joint
            next_block = end_site
            index += 1
        elif token == "{":
            open_blocks.append(next_block)
        elif token == "}":
            open_blocks.pop()
        elif token == "OFFSET":
            if open_blocks[-1] != end_site:
                take.rest_translation[open_blocks[-1]] = [float(value) for value in tokens[index : index + 3]]
            index += 3
        elif token == "CHANNELS":
            count = int(tokens[index])
            channels[open_blocks[-1]] = tokens[index + 1 : index + 1 + count]
            index += 1 + count
        elif token == "MOTION":
            break
    return channels, index


def bvh_joint_transform(channels: list[str], values: list[float], rest_translation: Vector) -> tuple[Vector, Quat]:
    """A joint without position channels stays at its rest translation."""
    has_position = any(channel.lower().endswith("position") for channel in channels)
    translation = [0.0, 0.0, 0.0] if has_position else list(rest_translation)
    rotation = q_identity()
    for channel, value in zip(channels, values, strict=True):
        axis = channel[0].upper()
        if channel.lower().endswith("position"):
            translation["XYZ".index(axis)] = value
        else:
            rotation = q_multiply(rotation, q_euler_axis(axis, value))
    return translation, q_normalize(rotation)


def read_bvh(path: pathlib.Path, target_fps: float) -> Take:
    tokens = path.read_text(encoding="utf-8", errors="replace").split()
    take = Take()
    channels, index = read_bvh_hierarchy(tokens, take)
    frame_count = int(tokens[index + 1])  # "Frames: N"
    source_fps = 1.0 / float(tokens[index + 4])  # "Frame Time: t"
    values = [float(token) for token in tokens[index + 5 :]]
    values_per_frame = sum(len(joint_channels) for joint_channels in channels)
    step = max(1, round(source_fps / target_fps))
    take.fps = source_fps / step
    for frame in range(0, frame_count, step):
        cursor = frame * values_per_frame
        translations: list[Vector] = []
        rotations: list[Quat] = []
        for joint_channels, rest_translation in zip(channels, take.rest_translation, strict=True):
            joint_values = values[cursor : cursor + len(joint_channels)]
            cursor += len(joint_channels)
            translation, rotation = bvh_joint_transform(joint_channels, joint_values, rest_translation)
            translations.append(translation)
            rotations.append(rotation)
        take.frame_translation.append(translations)
        take.frame_rotation.append(rotations)
    return take


ASF_LENGTH_UNIT_M = 0.0254 / 0.45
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


@dataclasses.dataclass
class AsfBone:
    direction: Vector = dataclasses.field(default_factory=lambda: [0.0, 0.0, 0.0])
    length_m: float = 0.0
    axis_deg: Vector = dataclasses.field(default_factory=lambda: [0.0, 0.0, 0.0])
    axis_order: str = "XYZ"
    turn_axes: list[str] = dataclasses.field(default_factory=list)  # its degrees of freedom; empty: it never turns


@dataclasses.dataclass
class AsfSkeleton:
    root_axes: list[str]
    bones: dict[str, AsfBone]
    children: dict[str, list[str]]


def meaningful_lines(path: pathlib.Path) -> list[list[str]]:
    """The words of every line that is neither empty nor a comment."""
    lines = [line.split() for line in path.read_text(encoding="utf-8", errors="replace").splitlines()]
    return [words for words in lines if words and not words[0].startswith("#")]


def read_asf_bone_field(bone: AsfBone, words: list[str]) -> None:
    field, values = words[0], words[1:]
    if field == "direction":
        bone.direction = [float(value) for value in values[:3]]
    elif field == "length":
        bone.length_m = float(values[0]) * ASF_LENGTH_UNIT_M
    elif field == "axis":
        bone.axis_deg = [float(value) for value in values[:3]]
        bone.axis_order = values[3] if len(values) > 3 else "XYZ"
    elif field == "dof":
        bone.turn_axes = [value[1].lower() for value in values]


def read_asf(path: pathlib.Path) -> AsfSkeleton:
    skeleton = AsfSkeleton(root_axes=[], bones={}, children={"root": []})
    section = ""
    bone = AsfBone()
    for words in meaningful_lines(path):
        if words[0].startswith(":"):
            section = words[0]
        elif section == ":root" and words[0] == "order":
            skeleton.root_axes = [word[1].lower() for word in words[1:] if word.upper().startswith("R")]
        elif section == ":bonedata" and words[0] == "begin":
            bone = AsfBone()
        elif section == ":bonedata" and words[0] == "name":
            skeleton.bones[words[1]] = bone
        elif section == ":bonedata":
            read_asf_bone_field(bone, words)
        elif section == ":hierarchy" and words[0] not in ("begin", "end"):
            skeleton.children.setdefault(words[0], []).extend(words[1:])
    return skeleton


def add_asf_joints(take: Take, skeleton: AsfSkeleton) -> dict[str, int]:
    """Returns the joint of every bone that turns."""
    joint_of_bone: dict[str, int] = {}

    def add_bone(name: str, parent_joint: int, offset: Vector) -> None:
        bone = skeleton.bones[name]
        end = v_scale(bone.direction, bone.length_m)
        if bone.turn_axes:
            parent_joint = take.add_joint(asf_joint_name(name), parent_joint, offset)
            joint_of_bone[name] = parent_joint
        else:
            end = v_add(offset, end)
        children = skeleton.children.get(name, [])
        if not children:
            take.add_joint(asf_joint_name(name) + "_end", parent_joint, end)
        for child in children:
            add_bone(child, parent_joint, end)

    root = take.add_joint("root", -1, [0.0, 0.0, 0.0])
    for child in skeleton.children["root"]:
        add_bone(child, root, [0.0, 0.0, 0.0])
    return joint_of_bone


def read_amc_frames(path: pathlib.Path) -> list[dict[str, list[float]]]:
    """Per frame, the values of each bone."""
    frames: list[dict[str, list[float]]] = []
    for words in meaningful_lines(path):
        if words[0].startswith(":"):
            continue
        if len(words) == 1 and words[0].isdigit():
            frames.append({})
        elif frames:
            frames[-1][words[0]] = [float(value) for value in words[1:]]
    return frames


def read_asf_amc(skeleton_path: pathlib.Path, motion_path: pathlib.Path, source_fps: float, target_fps: float) -> Take:
    """Reads a CMU ASF skeleton and one of its AMC takes. Each bone with degrees of freedom becomes a joint at the
    bone's start (where it turns); a bone without any turns with its parent, so it only lengthens the offset of its
    children. Leaf bones get an end joint so their direction is known."""
    skeleton = read_asf(skeleton_path)
    take = Take()
    joint_of_bone = add_asf_joints(take, skeleton)
    axes_of_bone = {
        name: asf_euler(list(skeleton.bones[name].axis_order.lower()), skeleton.bones[name].axis_deg)
        for name in joint_of_bone
    }
    step = max(1, round(source_fps / target_fps))
    take.fps = source_fps / step
    for values in read_amc_frames(motion_path)[::step]:
        translations = [list(translation) for translation in take.rest_translation]
        rotations = [q_identity() for _ in take.names]
        root = values.get("root", [0.0] * 6)
        translations[0] = [value * ASF_LENGTH_UNIT_M for value in root[:3]]
        rotations[0] = asf_euler(skeleton.root_axes, root[3 : 3 + len(skeleton.root_axes)])
        for name, joint in joint_of_bone.items():
            turn_axes = skeleton.bones[name].turn_axes
            turn = asf_euler(turn_axes, values.get(name, [0.0] * len(turn_axes)))
            axes = axes_of_bone[name]
            rotations[joint] = q_normalize(q_multiply(q_multiply(axes, turn), q_conj(axes)))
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


def glb_parents(document: dict) -> dict[int, int]:
    """{node index: its parent node}, without the roots."""
    return {child: index for index, node in enumerate(document["nodes"]) for child in node.get("children", [])}


def glb_skeleton(document: dict) -> tuple[list[int], list[int]]:
    """Node indices of the first skin's joints (in parent-first order) and their parent positions in that list."""
    joints = document["skins"][0]["joints"]
    parent_of_node = glb_parents(document)

    def parent_joint(node_index: int) -> int:
        parent = parent_of_node.get(node_index, -1)
        while parent >= 0 and parent not in joints:
            parent = parent_of_node.get(parent, -1)
        return parent

    parent_of = {joint: parent_joint(joint) for joint in joints}
    ordered: list[int] = []
    remaining = list(joints)
    while remaining:
        placeable = next(joint for joint in remaining if parent_of[joint] < 0 or parent_of[joint] in ordered)
        ordered.append(placeable)
        remaining.remove(placeable)
    return ordered, [ordered.index(parent_of[joint]) if parent_of[joint] >= 0 else -1 for joint in ordered]


def node_world_of_ancestors(document: dict, node_index: int) -> tuple[Vector, Quat, float]:
    """World translation, rotation and uniform scale of the non-joint ancestors above a root joint."""
    parent_of_node = glb_parents(document)
    chain = []
    parent = parent_of_node.get(node_index, -1)
    while parent >= 0:
        chain.append(parent)
        parent = parent_of_node.get(parent, -1)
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


@dataclasses.dataclass
class GlbTrack:
    """One animated translation or rotation of a joint."""

    joint: int
    path: str
    times: list[float]
    values: list[list[float]]
    interpolation: str

    def sample(self, time: float) -> list[float]:
        upper = next((k for k, t in enumerate(self.times) if t >= time), len(self.times) - 1)
        lower = max(0, upper - 1)
        span = self.times[upper] - self.times[lower]
        holds = span <= 1e-9 or self.interpolation == "STEP"
        alpha = 0.0 if holds else min(1.0, max(0.0, (time - self.times[lower]) / span))
        if self.interpolation == "CUBICSPLINE":  # in-tangent, value, out-tangent: read as straight lines
            a, b = self.values[lower * 3 + 1], self.values[upper * 3 + 1]
        else:
            a, b = self.values[lower], self.values[upper]
        if self.path == "translation":
            return [a[k] + (b[k] - a[k]) * alpha for k in range(3)]
        return q_slerp(q_normalize(a), q_normalize(b), alpha)


def read_glb_tracks(document: dict, binary: bytes, animation: dict, joints: list[int]) -> tuple[list[GlbTrack], float]:
    """The tracks of the joints and the length of the animation in seconds."""
    tracks = []
    duration = 0.0
    for channel in animation["channels"]:
        node_index, path = channel["target"].get("node"), channel["target"]["path"]
        if node_index not in joints:
            continue
        sampler = animation["samplers"][channel["sampler"]]
        times = [row[0] for row in read_accessor(document, binary, sampler["input"])]
        duration = max(duration, times[-1])
        if path in ("translation", "rotation"):
            values = read_accessor(document, binary, sampler["output"])
            interpolation = sampler.get("interpolation", "LINEAR")
            tracks.append(GlbTrack(joints.index(node_index), path, times, values, interpolation))
    return tracks, duration


def place_under_ancestors(document: dict, root_node: int, take: Take) -> None:
    """Moves the take into world space: applies the transform of the nodes above the skeleton's root joint."""
    position, rotation, scale = node_world_of_ancestors(document, root_node)
    poses = zip(
        [take.rest_translation, *take.frame_translation], [take.rest_rotation, *take.frame_rotation], strict=True
    )
    for translations, rotations in poses:
        translations[0] = v_add(position, v_scale(q_rotate(rotation, translations[0]), scale))
        rotations[0] = q_normalize(q_multiply(rotation, rotations[0]))
        if abs(scale - 1.0) > 1e-6:
            translations[1:] = [v_scale(translation, scale) for translation in translations[1:]]


def read_glb_take(path: pathlib.Path, animation_name: str, target_fps: float) -> Take:
    document, binary = read_glb(path)
    joints, parents = glb_skeleton(document)
    nodes = [document["nodes"][joint] for joint in joints]
    take = Take()
    take.fps = target_fps
    take.parents = parents
    take.names = [asf_joint_name(node.get("name", f"node{joint}")) for joint, node in zip(joints, nodes, strict=True)]
    take.rest_translation = [list(node.get("translation", [0.0, 0.0, 0.0])) for node in nodes]
    take.rest_rotation = [q_normalize(list(node.get("rotation", [0.0, 0.0, 0.0, 1.0]))) for node in nodes]
    animations = {animation.get("name", "?"): animation for animation in reversed(document.get("animations", []))}
    if animation_name not in animations:
        names = ", ".join(animations)
        raise SystemExit(f"{path.name}: no animation '{animation_name}'. Animations: {names}")
    tracks, duration = read_glb_tracks(document, binary, animations[animation_name], joints)
    for frame in range(max(2, round(duration * target_fps) + 1)):
        translations = [list(translation) for translation in take.rest_translation]
        rotations = [list(rotation) for rotation in take.rest_rotation]
        for track in tracks:
            animated = translations if track.path == "translation" else rotations
            animated[track.joint] = track.sample(min(duration, frame / target_fps))
        take.frame_translation.append(translations)
        take.frame_rotation.append(rotations)
    place_under_ancestors(document, joints[0], take)
    return take


def side_of(name: str) -> str:
    """ "left", "right" or "" from a joint name of any rig."""
    if len(name) > 1 and name[0] in "LR" and name[1].isupper():  # CMU BVH: LHipJoint, RThumb
        return "left" if name[0] == "L" else "right"
    lower = name.lower().replace("-", "_").replace(".", "_").replace(":", "_")
    for side in ("left", "right"):
        letter = side[0]
        if side in lower or lower.startswith(f"{letter}_") or lower.endswith(f"_{letter}") or f"_{letter}_" in lower:
            return side
    return ""


class JointTree:
    """A source skeleton's joints with their children and the number of joints below each."""

    def __init__(self, take: Take) -> None:
        self.names = take.names
        self.children: list[list[int]] = [[] for _ in take.names]
        self.sizes = [1] * len(take.names)
        for joint in reversed(range(len(take.names))):
            parent = take.parents[joint]
            if parent >= 0:
                self.children[parent].insert(0, joint)
                self.sizes[parent] += self.sizes[joint]

    def side(self, joint: int) -> str:
        return side_of(self.names[joint])

    def branches(self, joint: int, min_joints: int) -> list[int]:
        """The children with at least min_joints joints: limbs and spine, without twist and helper leaves."""
        return [child for child in self.children[joint] if self.sizes[child] >= min_joints]

    def splits_left_and_right(self, branches: list[int]) -> bool:
        return {"left", "right"} <= {self.side(branch) for branch in branches}

    def main_child(self, joint: int) -> int:
        """The child with the most joints below it, the first one of equals."""
        return max(self.children[joint], key=lambda child: (self.sizes[child], -child))

    def main_chain(self, start: int, length: int) -> list[int]:
        chain = [start]
        while len(chain) < length and self.children[chain[-1]]:
            chain.append(self.main_child(chain[-1]))
        return chain


def find_leg(tree: JointTree, leg_root: int, hips: int, rest_positions: list[Vector]) -> list[int]:
    """Thigh, shin, foot and toes. A joint at the hips' own position (CMU BVH LHipJoint) is a pelvis helper."""

    def same_place(a: int, b: int) -> bool:
        return v_length(v_sub(rest_positions[a], rest_positions[b])) < 1e-4

    chain = tree.main_chain(leg_root, 4)
    while len(chain) >= 2 and (same_place(chain[1], chain[0]) or same_place(chain[0], hips)):
        chain = tree.main_chain(chain[1], 4)
    return chain


def find_spine(tree: JointTree, spine_root: int) -> list[int]:
    """The joints from spine_root up to the one the arms branch from."""
    chain = [spine_root]
    while not tree.splits_left_and_right(tree.branches(chain[-1], 2)):
        if not tree.children[chain[-1]]:
            raise SystemExit("spine chain ended before the shoulders")
        chain.append(tree.main_child(chain[-1]))
    return chain


def name_spine(chain: list[int]) -> dict[str, int]:
    if len(chain) == 1:
        return {"upperChest": chain[0]}
    if len(chain) == 2:
        return {"spine": chain[0], "upperChest": chain[1]}
    chest = chain[len(chain) // 2] if len(chain) > 3 else chain[1]
    return {"spine": chain[0], "upperChest": chain[-1], "chest": chest}


def find_neck_and_head(tree: JointTree, shoulders: int) -> dict[str, int]:
    """The head is the joint named so within three joints of the neck, else the one after the neck."""
    candidates = [child for child in tree.children[shoulders] if tree.side(child) == ""]
    if not candidates:
        return {}
    chain = tree.main_chain(max(candidates, key=lambda child: tree.sizes[child]), 2)
    found = dict(zip(("neck", "head"), chain, strict=False))
    level = [chain[0]]
    for _ in range(3):
        level = [child for joint in level for child in tree.children[joint]]
        named = [joint for joint in level if "head" in tree.names[joint].lower() and tree.children[joint]]
        if named:
            found["head"] = max(named, key=lambda joint: tree.sizes[joint])
            break
    return found


def map_humanoid(take: Take, rest_positions: list[Vector]) -> dict[str, int]:
    """Finds the humanoid bones from the hierarchy. Returns VRM bone name -> joint index."""
    tree = JointTree(take)
    hips = next(
        (
            joint
            for joint in range(len(take.names))
            if len(tree.branches(joint, 3)) >= 3 and tree.splits_left_and_right(tree.branches(joint, 3))
        ),
        None,
    )
    if hips is None:
        raise SystemExit("no hips joint with two leg chains and a spine was found")
    mapping = {"hips": hips}
    limbs = tree.branches(hips, 3)
    for side in ("left", "right"):
        leg = find_leg(tree, next(joint for joint in limbs if tree.side(joint) == side), hips, rest_positions)
        mapping.update(zip((f"{side}{part}" for part in LEG_PARTS), leg, strict=False))
    spine = find_spine(tree, next(joint for joint in limbs if tree.side(joint) == ""))
    mapping.update(name_spine(spine))
    mapping.update(find_neck_and_head(tree, spine[-1]))
    for side in ("left", "right"):
        shoulders = [joint for joint in tree.children[spine[-1]] if tree.side(joint) == side]
        arm = tree.main_chain(max(shoulders, key=lambda joint: tree.sizes[joint]), 4)
        mapping.update(zip((f"{side}{part}" for part in ARM_PARTS), arm, strict=False))
    return mapping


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
        self.pelvis_to_spine = v_sub(positions[index["spine_01"]], positions[index["pelvis"]])
        self.segment_offset = {
            (a, b): v_sub(positions[index[node_b]], positions[index[node_a]])
            for (a, node_a), (b, node_b) in zip(TORSO_NODES, TORSO_NODES[1:], strict=False)
        }
        self.arm_offset: dict[str, Vector] = {}
        for side, suffix in (("left", "l"), ("right", "r")):
            shoulder, upper, lower, hand = (f"{side}{part}" for part in ARM_PARTS)
            clavicle, upperarm, lowerarm, wrist = (
                positions[index[f"{part}_{suffix}"]] for part in ("clavicle", "upperarm", "lowerarm", "hand")
            )
            self.arm_offset[shoulder] = v_sub(clavicle, positions[index["spine_03"]])
            self.arm_offset[upper] = v_sub(upperarm, clavicle)
            for start, end, bones in ((upperarm, lowerarm, (upper, lower)), (lowerarm, wrist, (lower, hand))):
                self.arm_offset[bones[1]] = v_scale(self.segment_direction[bones], v_length(v_sub(end, start)))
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


class HumanoidMotion:
    """World-space rotation deltas from the calibrated T-pose and hips positions, facing +Z, per frame."""

    def __init__(self) -> None:
        self.fps = 30.0
        self.deltas: list[dict[str, Quat]] = []
        self.hips: list[Vector] = []  # metres in mannequin scale, ground at y = 0
        self.left_foot: list[Vector] = []  # ankle positions, same frame


def torso_direction(mannequin: Mannequin, parent_bone: str, child_bone: str) -> Vector | None:
    """Mannequin direction from parent_bone to child_bone, which may skip torso bones the source lacks."""
    first, last = TORSO_BONES.index(parent_bone), TORSO_BONES.index(child_bone)
    total = [0.0, 0.0, 0.0]
    for a, b in itertools.pairwise(TORSO_BONES[first : last + 1]):
        total = v_add(total, mannequin.segment_offset[(a, b)])
    return v_normalize(total) if v_length(total) > 1e-6 else None


TORSO_SWING_SHARE = {"spine": 0.4, "chest": 0.75}


def torso_chord(deltas: dict[str, Quat], mannequin: Mannequin) -> Vector:
    """Pelvis to head of the mannequin posed by world rotation deltas (deltas from retarget, before local_deltas)."""
    chord = q_rotate(deltas["hips"], mannequin.pelvis_to_spine)
    for parent_bone, child_bone in itertools.pairwise(TORSO_BONES):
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


def facing_basis(rest_positions: list[Vector], mapping: dict[str, int]) -> Quat:
    """The turn about +Y (up in both BVH and glTF) that puts the character's left on +X."""
    left = v_sub(rest_positions[mapping["leftUpperLeg"]], rest_positions[mapping["rightUpperLeg"]])
    basis = q_axis_angle([0.0, 1.0, 0.0], -math.atan2(-left[2], left[0])) if v_length(left) > 1e-6 else q_identity()
    if v_dot(q_rotate(basis, left), [1.0, 0.0, 0.0]) < 0.0:
        basis = q_multiply(q_axis_angle([0.0, 1.0, 0.0], math.pi), basis)
    return basis


def calibrate_t_pose(
    mapping: dict[str, int],
    positions: list[Vector],
    rotations: list[Quat],
    mannequin: Mannequin,
    *,
    straight_neck: bool = False,
) -> dict[str, Quat]:
    """World rotations of the source's rest pose with every limb and torso segment turned onto the mannequin's."""
    t_pose = {bone: rotations[joint] for bone, joint in mapping.items()}

    def align(chain: list[str], target_of: Callable[[str, str], Vector | None]) -> None:
        swing = q_identity()
        for parent_bone, child_bone in itertools.pairwise(chain):
            raw = v_sub(positions[mapping[child_bone]], positions[mapping[parent_bone]])
            target = target_of(parent_bone, child_bone)
            if v_length(raw) < 1e-6 or target is None:
                continue
            current = q_rotate(swing, v_normalize(raw))
            swing = q_normalize(q_multiply(q_shortest_arc(current, target), swing))
            for bone in (parent_bone, child_bone):
                t_pose[bone] = q_normalize(q_multiply(swing, rotations[mapping[bone]]))

    for side in ("left", "right"):
        for limb in (ARM_PARTS[1:], LEG_PARTS):
            bones = [f"{side}{part}" for part in limb]
            align(
                list(itertools.takewhile(mapping.__contains__, bones)),
                lambda parent, child: mannequin.segment_direction[(parent, child)],
            )
    align(
        [bone for bone in TORSO_BONES if bone in mapping],
        lambda parent, child: torso_direction(mannequin, parent, child),
    )
    if straight_neck:
        for bone in ("neck", "head"):
            t_pose[bone] = rotations[mapping[bone]]
    for side in ("left", "right"):
        for bone in (f"{side}Foot", f"{side}Toes"):
            if bone in t_pose:
                t_pose[bone] = q_normalize(q_multiply(mannequin.foot_correction[side], t_pose[bone]))
    return t_pose


def posed_foot(hips: Vector, deltas: dict[str, Quat], mannequin: Mannequin, side: str) -> tuple[Vector, Vector]:
    """Ankle position and ankle-to-ball vector of the mannequin posed by world rotation deltas."""
    upper, lower, foot = (f"{side}{part}" for part in ("UpperLeg", "LowerLeg", "Foot"))
    thigh_m, shin_m = mannequin.leg_lengths[side]
    ankle = v_add(hips, q_rotate(deltas["hips"], mannequin.hip_offset[side]))
    ankle = v_add(ankle, v_scale(q_rotate(deltas[upper], mannequin.segment_direction[(upper, lower)]), thigh_m))
    ankle = v_add(ankle, v_scale(q_rotate(deltas[lower], mannequin.segment_direction[(lower, foot)]), shin_m))
    bind_foot = q_rotate(mannequin.foot_correction[side], mannequin.segment_direction[(foot, f"{side}Toes")])
    return ankle, v_scale(q_rotate(deltas[foot], bind_foot), mannequin.foot_length[side])


def interpolate_contacts(contacts: list[tuple[int, float]], frame: int, fallback: float) -> float:
    """Height at a frame between the contacts around it."""
    after = bisect.bisect_left(contacts, (frame, -math.inf))
    if not contacts:
        return fallback
    if after == 0 or after == len(contacts):
        return contacts[min(after, len(contacts) - 1)][1]
    (first, low), (last, high) = contacts[after - 1], contacts[after]
    return low + (high - low) * (frame - first) / (last - first)


def stand_on_ground(motion: HumanoidMotion, mannequin: Mannequin) -> None:
    """Levels the feet and puts the soles on y = 0. Measured on the posed mannequin: its hips, legs and feet have other
    proportions than the source's, whose foot joints may also sit at another height above the sole."""

    def slope(foot: Vector) -> float:
        return math.atan2(foot[1], math.hypot(foot[0], foot[2]))

    few = max(3, len(motion.hips) // 20)
    resting_speed_mps = 0.6
    sole_heights = [math.inf] * len(motion.hips)
    for side in ("left", "right"):
        feet = [
            posed_foot(hips, deltas, mannequin, side) for hips, deltas in zip(motion.hips, motion.deltas, strict=True)
        ]
        moved_m = [v_length(v_sub(b[0], a[0])) for a, b in itertools.pairwise(feet)]
        # A sole lies flat on the ground while its ankle rests, which it does not in a take that never stands.
        resting = sorted(range(len(moved_m)), key=moved_m.__getitem__)[:few]
        rests = moved_m[resting[-1]] * motion.fps < resting_speed_mps
        ball_height_m = mannequin.ball_height_m[side]
        level = math.asin((ball_height_m - mannequin.ankle_height_m) / mannequin.foot_length[side])
        flat = sorted(slope(feet[frame][1]) for frame in resting)[len(resting) // 2] if rests else level
        correction = q_axis_angle([1.0, 0.0, 0.0], flat - level)
        for frame, (hips, deltas) in enumerate(zip(motion.hips, motion.deltas, strict=True)):
            for bone in (f"{side}Foot", f"{side}Toes"):
                if bone in deltas:
                    deltas[bone] = q_normalize(q_multiply(deltas[bone], correction))
            ankle, foot = posed_foot(hips, deltas, mannequin, side)
            sole_heights[frame] = min(
                sole_heights[frame], ankle[1] - mannequin.ankle_height_m, ankle[1] + foot[1] - ball_height_m
            )
    # The lowest soles stand on the ground; the very lowest twentieth may be noise.
    ground = sorted(sole_heights)[len(sole_heights) // 20]
    near_ground_m, smooth_sec = 0.07, 0.1
    contacts: dict[int, float] = {}
    for side in ("left", "right"):
        feet = [
            posed_foot(hips, deltas, mannequin, side) for hips, deltas in zip(motion.hips, motion.deltas, strict=True)
        ]
        balls = [v_add(*foot) for foot in feet]
        for frame, ((ankle, _), ball) in enumerate(zip(feet, balls, strict=True)):
            before, after = max(0, frame - 1), min(len(feet) - 1, frame + 1)
            sole = min(ankle[1] - mannequin.ankle_height_m, ball[1] - mannequin.ball_height_m[side])
            speed = v_length(v_sub(balls[after], balls[before])) * motion.fps / max(1, after - before)
            if speed < resting_speed_mps and sole < ground + near_ground_m:
                contacts[frame] = min(contacts.get(frame, math.inf), sole)
    lowered = [interpolate_contacts(sorted(contacts.items()), frame, ground) for frame in range(len(motion.hips))]
    reach = round(smooth_sec * motion.fps)
    for frame, hips in enumerate(motion.hips):
        window = lowered[max(0, frame - reach) : frame + reach + 1]
        hips[1] -= sum(window) / len(window)


def retarget(
    take: Take, mannequin: Mannequin, *, match_lean: bool = False, straight_neck: bool = False
) -> HumanoidMotion:
    rest_positions, rest_rotations = take.world(take.rest_translation, take.rest_rotation)
    mapping = map_humanoid(take, rest_positions)
    head_joint = mapping.get("head", mapping["upperChest"])
    if rest_positions[head_joint][1] <= rest_positions[mapping["hips"]][1]:
        raise SystemExit("source rest pose is not Y-up (head below hips)")
    basis = facing_basis(rest_positions, mapping)
    rest_positions = [q_rotate(basis, position) for position in rest_positions]
    rest_rotations = [q_normalize(q_multiply(basis, rotation)) for rotation in rest_rotations]
    t_pose = calibrate_t_pose(mapping, rest_positions, rest_rotations, mannequin, straight_neck=straight_neck)

    hips_height = rest_positions[mapping["hips"]][1]
    source_leg = 0.5 * (
        (hips_height - rest_positions[mapping["leftFoot"]][1]) + (hips_height - rest_positions[mapping["rightFoot"]][1])
    )
    scale = mannequin.leg_length_m / source_leg

    motion = HumanoidMotion()
    motion.fps = take.fps
    for translations, rotations in zip(take.frame_translation, take.frame_rotation, strict=True):
        positions, world = take.world(translations, rotations)
        deltas = {
            bone: q_normalize(q_multiply(q_normalize(q_multiply(basis, world[joint])), q_conj(t_pose[bone])))
            for bone, joint in mapping.items()
        }
        if match_lean and all(bone in mapping for bone in TORSO_BONES):
            source_chord = q_rotate(basis, v_sub(positions[mapping["head"]], positions[mapping["hips"]]))
            match_torso_lean(deltas, source_chord, mannequin)
        hips, left_foot = (v_scale(q_rotate(basis, positions[mapping[bone]]), scale) for bone in ("hips", "leftFoot"))
        motion.deltas.append(deltas)
        motion.hips.append(hips)
        motion.left_foot.append(left_foot)
    stand_on_ground(motion, mannequin)
    return motion


def neck_bent_back_deg(motion: HumanoidMotion) -> float:
    """How far the neck tips back against the chest, averaged over the take."""

    def looks_up_rad(rotation: Quat) -> float:
        return math.asin(max(-1.0, min(1.0, q_rotate(rotation, [0.0, 0.0, 1.0])[1])))

    bends = [
        looks_up_rad(deltas["neck"]) - looks_up_rad(deltas["upperChest"])
        for deltas in motion.deltas
        if "neck" in deltas and "upperChest" in deltas
    ]
    return math.degrees(sum(bends) / len(bends)) if bends else 0.0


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


def smooth_rotations(rotations: list[Quat], sigma_frames: float) -> list[Quat]:
    """Gaussian weighted averages; past either end, the end rotation repeats."""
    same_hemisphere = [rotations[0]]  # so averaging the components does not cancel
    for rotation in rotations[1:]:
        flip = sum(a * b for a, b in zip(rotation, same_hemisphere[-1], strict=True)) < 0.0
        same_hemisphere.append([-c for c in rotation] if flip else rotation)
    radius = max(1, math.ceil(3.0 * sigma_frames))
    kernel = [math.exp(-0.5 * (k / sigma_frames) ** 2) for k in range(-radius, radius + 1)]
    padded = [same_hemisphere[0]] * radius + same_hemisphere + [same_hemisphere[-1]] * radius
    smoothed = []
    for index in range(len(rotations)):
        total = [0.0, 0.0, 0.0, 0.0]
        for weight, sample in zip(kernel, padded[index : index + len(kernel)], strict=True):
            total = [t + weight * c for t, c in zip(total, sample, strict=True)]
        smoothed.append(q_normalize(total))
    return smoothed


def smooth_arms_and_head(motion: HumanoidMotion, cutoff_hz: float) -> None:
    """Zero-phase Gaussian low-pass (-3 dB at cutoff_hz) of the arm and head rotations, local to their parents: a
    take whose arms flick between swings settles into smooth swings. Spine, pelvis and legs (the motion matching
    features and the balance over the feet) are untouched; fingers keep their pose on the hand."""
    sigma = 0.1325 / cutoff_hz * motion.fps
    locals_ = [local_deltas(d) for d in motion.deltas]
    for bone in SMOOTHED_LIMB_BONES:
        for local, smoothed in zip(locals_, smooth_rotations([local[bone] for local in locals_], sigma), strict=True):
            local[bone] = smoothed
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


Leg = tuple[Vector, Vector, Vector, Vector, list[Quat]]


def leg_segments(hips: Vector, pose: dict[str, Quat], mannequin: Mannequin, side: str) -> Leg:
    """Hip joint position, thigh, shin and foot vectors, and the world rotations of the three segments."""
    upper, lower, foot = (f"{side}{part}" for part in ("UpperLeg", "LowerLeg", "Foot"))
    upper_world = q_multiply(pose["hips"], pose[upper])
    lower_world = q_multiply(upper_world, pose[lower])
    foot_world = q_multiply(lower_world, pose[foot])
    upper_length, lower_length = mannequin.leg_lengths[side]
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


# How far the skin of the mannequin lies around its joints.
LYING_RADII_M = {"hips": 0.11, "chest": 0.12, "upperChest": 0.12, "head": 0.10}
KNEE_RADIUS_M = 0.06
HAND_RADIUS_M = 0.03
HAND_LENGTH_M = 0.18


def pose_torso_and_arms(
    hips: Vector, pose: dict[str, Quat], mannequin: Mannequin
) -> tuple[dict[str, Vector], dict[str, Quat]]:
    """Positions and world rotations of the hips, the torso and the arms."""
    offsets = {"spine": mannequin.pelvis_to_spine, **mannequin.arm_offset}
    offsets.update(
        {child: mannequin.segment_offset[(parent, child)] for parent, child in itertools.pairwise(TORSO_BONES)}
    )
    positions, world = {"hips": hips}, {"hips": pose["hips"]}
    for bone in HUMANOID_ORDER:
        parent = HUMANOID_PARENT[bone]
        if parent and bone in offsets:
            positions[bone] = v_add(positions[parent], q_rotate(world[parent], offsets[bone]))
            world[bone] = q_normalize(q_multiply(world[parent], pose[bone]))
    return positions, world


def rest_on_ground(hips: list[Vector], locals_: list[dict[str, Quat]], mannequin: Mannequin, fps: float) -> None:
    """Puts whatever part of the body is lowest on the ground in every frame, and bends the arms so that no hand is
    below it: somebody who gets up touches the ground all the time, with the body, the knees or the feet."""
    smooth_sec = 0.1
    lowest = []
    for position, pose in zip(hips, locals_, strict=True):
        joints, _ = pose_torso_and_arms(position, pose, mannequin)
        heights = [joints[bone][1] - radius_m for bone, radius_m in LYING_RADII_M.items()]
        for side in ("left", "right"):
            hip, thigh, shin, foot, _ = leg_segments(position, pose, mannequin, side)
            knee = v_add(hip, thigh)
            ankle = v_add(knee, shin)
            heights += [
                knee[1] - KNEE_RADIUS_M,
                ankle[1] - mannequin.ankle_height_m,
                ankle[1] + foot[1] - mannequin.ball_height_m[side],
            ]
        lowest.append(min(heights))
    reach = round(smooth_sec * fps)
    for frame, (position, pose) in enumerate(zip(hips, locals_, strict=True)):
        window = lowest[max(0, frame - reach) : frame + reach + 1]
        position[1] -= sum(window) / len(window)
        for side in ("left", "right"):
            lift_hand(position, pose, side, mannequin)
    for side in ("left", "right"):
        lift_fingers(hips, locals_, side, mannequin, fps)


def lift_hand(hips: Vector, pose: dict[str, Quat], side: str, mannequin: Mannequin) -> None:
    joints, world = pose_torso_and_arms(hips, pose, mannequin)
    shoulder, upper, lower, hand = (f"{side}{part}" for part in ARM_PARTS)
    if joints[hand][1] >= HAND_RADIUS_M:
        return
    target = [joints[hand][0], HAND_RADIUS_M, joints[hand][2]]
    old_upper, old_lower = v_sub(joints[lower], joints[upper]), v_sub(joints[hand], joints[lower])
    elbow_side = v_add(v_normalize(old_upper), [0.0, 0.5, 0.0])
    new_upper, new_lower = bend_leg(v_sub(target, joints[upper]), v_length(old_upper), v_length(old_lower), elbow_side)
    turns = [
        q_shortest_arc(v_normalize(old), v_normalize(new))
        for old, new in ((old_upper, new_upper), (old_lower, new_lower))
    ]
    upper_world, lower_world = (
        q_normalize(q_multiply(turn, world[bone])) for turn, bone in zip(turns, (upper, lower), strict=True)
    )
    pose[upper] = q_normalize(q_multiply(q_conj(world[shoulder]), upper_world))
    pose[lower] = q_normalize(q_multiply(q_conj(upper_world), lower_world))
    pose[hand] = q_normalize(q_multiply(q_conj(lower_world), world[hand]))


def lift_fingers(
    hips: list[Vector], locals_: list[dict[str, Quat]], side: str, mannequin: Mannequin, fps: float
) -> None:
    """Bends the wrist so that the hand lies on the ground instead of pointing into it."""
    lower, hand = f"{side}LowerArm", f"{side}Hand"
    posed = [pose_torso_and_arms(position, pose, mannequin) for position, pose in zip(hips, locals_, strict=True)]
    points = [q_rotate(world[hand], mannequin.segment_direction[(lower, hand)]) for _, world in posed]
    reach = round(0.3 * fps)
    turns = []
    for frame, (joints, world) in enumerate(posed):
        lowest = (HAND_RADIUS_M - joints[hand][1]) / HAND_LENGTH_M
        turn = q_identity()
        if points[frame][1] < lowest:
            # A hand that hangs straight down points nowhere along the ground: its neighbors say where.
            window = points[max(0, frame - reach) : frame + reach + 1]
            heading = v_normalize([sum(point[0] for point in window), 0.0, sum(point[2] for point in window)])
            along_ground = v_scale(heading, math.sqrt(1.0 - lowest**2))
            turn = q_shortest_arc(points[frame], [along_ground[0], lowest, along_ground[2]])
        # In the space of the forearm, where the turns of neighboring frames are alike.
        turns.append(q_multiply(q_conj(world[lower]), q_multiply(turn, world[lower])))
    for turn, pose in zip(smooth_rotations(turns, 0.06 * fps), locals_, strict=True):
        pose[hand] = q_normalize(q_multiply(turn, pose[hand]))


def bend_leg(
    to_ankle: Vector, upper_length: float, lower_length: float, knee_direction: Vector
) -> tuple[Vector, Vector]:
    """Thigh and shin vectors of a leg that reaches from its hip to the ankle with its knee toward knee_direction."""
    distance = min(v_length(to_ankle), (upper_length + lower_length) * 0.9995)
    direction = v_normalize(to_ankle)
    knee_side = v_normalize(v_sub(knee_direction, v_scale(direction, v_dot(knee_direction, direction))))
    along = (upper_length**2 - lower_length**2 + distance**2) / (2.0 * distance)
    out = math.sqrt(max(0.0, upper_length**2 - along**2))
    thigh = v_add(v_scale(direction, along), v_scale(knee_side, out))
    return thigh, v_sub(v_scale(direction, distance), thigh)


def move_ankle(pose: dict[str, Quat], side: str, leg: Leg, offset: Vector) -> None:
    """Two-bone IK that moves one ankle, keeping the knee's side and the foot's world rotation."""
    _, thigh, shin, _, (upper_world, lower_world, foot_world) = leg
    upper_length, lower_length = v_length(thigh), v_length(shin)
    to_ankle = v_add(v_add(thigh, shin), offset)
    new_thigh, new_shin = bend_leg(to_ankle, upper_length, lower_length, thigh)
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
    thigh, shin = bend_leg(to_ankle, upper_length, lower_length, q_rotate(turn, [0.0, 0.0, 1.0]))

    def facing(segment: tuple[str, str], target: Vector) -> Quat:
        return q_normalize(
            q_multiply(q_shortest_arc(q_rotate(turn, mannequin.segment_direction[segment]), target), turn)
        )

    upper_world = facing((upper, lower), v_normalize(thigh))
    lower_world = facing((lower, foot), v_normalize(shin))
    pose[upper] = q_normalize(q_multiply(q_conj(pose["hips"]), upper_world))
    pose[lower] = q_normalize(q_multiply(q_conj(upper_world), lower_world))
    pose[foot] = q_normalize(q_multiply(q_conj(lower_world), turn))


X_AXIS = [1.0, 0.0, 0.0]
Z_AXIS = [0.0, 0.0, 1.0]


def turn_bone(pose: dict[str, Quat], bone: str, axis: Vector, angle_rad: float) -> None:
    pose[bone] = q_normalize(q_multiply(q_axis_angle(axis, angle_rad), pose[bone]))


def turn_about(axis: Vector, current: Vector, wanted: Vector) -> Quat:
    """The turn about axis that brings current as close to wanted as it can."""
    current = v_normalize(v_sub(current, v_scale(axis, v_dot(current, axis))))
    wanted = v_normalize(v_sub(wanted, v_scale(axis, v_dot(wanted, axis))))
    return q_axis_angle(axis, math.atan2(v_dot(axis, v_cross(current, wanted)), v_dot(current, wanted)))


def hang_arm(pose: dict[str, Quat], side: str, breath: float, mannequin: Mannequin) -> None:
    """Shoulder rising with the breath, arm a little off the body, elbow soft, palm turned back."""
    outward = 1.0 if side == "left" else -1.0
    palm_back_rad = math.radians(15.0)
    turn_bone(pose, f"{side}Shoulder", Z_AXIS, outward * math.radians(3.0 + 2.5 * breath))
    shoulder = q_identity()
    for bone in ("hips", "spine", "chest", "upperChest", f"{side}Shoulder"):
        shoulder = q_multiply(shoulder, pose[bone])
    upper = q_multiply(shoulder, pose[f"{side}UpperArm"])
    lower = q_multiply(upper, pose[f"{side}LowerArm"])
    hand = q_multiply(lower, pose[f"{side}Hand"])
    swing = q_multiply(q_axis_angle(Z_AXIS, outward * math.radians(2.0)), q_axis_angle(X_AXIS, math.radians(5.0)))
    bend = q_multiply(q_axis_angle(X_AXIS, -math.radians(13.0)), swing)
    upper, lower, hand = q_multiply(swing, upper), q_multiply(bend, lower), q_multiply(bend, hand)
    twist = turn_about(
        q_rotate(lower, mannequin.segment_direction[(f"{side}LowerArm", f"{side}Hand")]),
        q_rotate(hand, [0.0, 0.0, -1.0]),
        [outward * math.sin(palm_back_rad), 0.0, -math.cos(palm_back_rad)],
    )
    lower, hand = q_multiply(twist, lower), q_multiply(twist, hand)
    pose[f"{side}UpperArm"] = q_normalize(q_multiply(q_conj(shoulder), upper))
    pose[f"{side}LowerArm"] = q_normalize(q_multiply(q_conj(upper), lower))
    pose[f"{side}Hand"] = q_normalize(q_multiply(q_conj(lower), hand))


def relax_stance(hips: list[Vector], locals_: list[dict[str, Quat]], mannequin: Mannequin, fps: float) -> None:
    """Turns a stiff standing loop (straight knees and elbows, even weight) into a relaxed one: weight on the left leg,
    right knee soft with that foot a little ahead and turned out, loose elbows, visible breathing."""
    hip_shift_m, hip_sway_m, hip_drop_m = 0.028, 0.008, 0.005
    right_foot_offset = [-0.015, 0.0, 0.06]
    foot_yaw_rad = {"left": math.radians(7.0), "right": math.radians(-12.0)}
    pelvis_tilt_rad = math.radians(3.0)
    breath_sec = 4.0
    pelvis_tilt_share = {"hips": 1.0, "spine": -0.8, "chest": -0.6, "neck": 0.4}

    span = len(hips) - 1
    breaths = max(1, round(span / fps / breath_sec))
    for frame, pose in enumerate(locals_):
        cycle = 2.0 * math.pi * frame / span
        breath = 0.5 - 0.5 * math.cos(breaths * cycle)
        ankles = {}
        for side in ("left", "right"):
            hip, thigh, shin, _, _ = leg_segments(hips[frame], pose, mannequin, side)
            ankles[side] = v_add(hip, v_add(thigh, shin))

        for bone, share in pelvis_tilt_share.items():
            turn_bone(pose, bone, Z_AXIS, share * pelvis_tilt_rad)
        sway = hip_shift_m + hip_sway_m * math.sin(cycle)
        hips[frame] = v_add(hips[frame], [sway, -hip_drop_m, 0.0])
        for side in ("left", "right"):
            hip = leg_segments(hips[frame], pose, mannequin, side)[0]
            target = v_add(ankles[side], right_foot_offset) if side == "right" else ankles[side]
            stand_leg(pose, side, hip, target, foot_yaw_rad[side], mannequin)

        lift = math.radians(2.2) * breath
        turn_bone(pose, "chest", X_AXIS, -lift)
        turn_bone(pose, "neck", X_AXIS, 0.8 * lift)
        for side in ("left", "right"):
            hang_arm(pose, side, breath, mannequin)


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


@dataclasses.dataclass
class ClipPoses:
    """The frames of one clip: hips positions in metres and rotations local to the humanoid parent."""

    hips: list[Vector]
    rotations: list[dict[str, Quat]]

    @property
    def span(self) -> int:
        """Frames from the first to the last."""
        return len(self.hips) - 1


def choose_frames(motion: HumanoidMotion, clip_source: dict) -> tuple[int, int]:
    """First and last source frame of the clip."""
    if clip_source.get("loop", True) and clip_source.get("find_loop", True):
        return find_loop(
            motion,
            clip_source.get("min_loop_sec", 0.7),
            clip_source.get("max_loop_sec", 1.6),
            clip_source.get("max_turn_deg", 12.0),
            tuple(clip_source["window_sec"]) if "window_sec" in clip_source else None,
            clip_source.get("travel"),
            clip_source.get("min_speed_mps", 0.0),
        )
    window = clip_source.get("window_sec", [0.0, (len(motion.deltas) - 1) / motion.fps])
    start = max(0, int(round(window[0] * motion.fps)))
    end = min(len(motion.deltas) - 1, int(round(window[1] * motion.fps)))
    return start, end


def move_to_origin(hips: list[Vector], in_place: bool) -> None:
    """Starts the clip at the origin; in place also takes out its travel."""
    first, last = list(hips[0]), list(hips[-1])
    span = len(hips) - 1
    for frame, position in enumerate(hips):
        alpha = frame / span if span > 0 and in_place else 0.0
        for axis in (0, 2):
            position[axis] -= first[axis] + (last[axis] - first[axis]) * alpha


def close_loop(poses: ClipPoses, in_place: bool) -> None:
    """Spreads the difference between the last and the first frame over the clip, so it loops exactly."""
    first, last = poses.rotations[0], poses.rotations[-1]
    residual = {bone: q_log(q_multiply(last[bone], q_conj(first[bone]))) for bone in HUMANOID_ORDER}
    height_residual = poses.hips[-1][1] - poses.hips[0][1]
    for frame, (hips, rotations) in enumerate(zip(poses.hips, poses.rotations, strict=True)):
        alpha = frame / poses.span
        for bone in HUMANOID_ORDER:
            correction = q_exponential(v_scale(residual[bone], -alpha))
            rotations[bone] = q_normalize(q_multiply(correction, rotations[bone]))
        hips[1] -= height_residual * alpha
    if in_place:
        poses.hips[-1] = list(poses.hips[0])


def start_at_left_strike(poses: ClipPoses, motion: HumanoidMotion, start: int, travel: list[float]) -> None:
    """Rotates a closed loop so it starts where the left foot reaches farthest along the travel direction."""
    yaws = unwrapped_yaws(motion)

    def reach(frame: int) -> float:
        offset = v_sub(motion.left_foot[start + frame], motion.hips[start + frame])
        local = q_rotate(q_axis_angle([0.0, 1.0, 0.0], -yaws[start + frame]), offset)
        return local[0] * travel[0] + local[2] * travel[1]

    span = poses.span
    strike = max(range(span), key=reach)
    order = [*range(strike, span), *range(strike)]
    poses.hips = [poses.hips[frame] for frame in order] + [list(poses.hips[strike])]
    poses.rotations = [poses.rotations[frame] for frame in order] + [dict(poses.rotations[strike])]


def shape_hips_height(frames: list[dict], clip_source: dict, fps: float) -> None:
    """Takes out the hips rise of a jump phase, which the character controller's jump arc already makes."""
    hold_from_sec = clip_source.get("hold_hips_height_from_sec")
    if hold_from_sec is not None:
        first_held = round(hold_from_sec * fps)
        for frame in frames[first_held:]:
            frame["hips"][1] = frames[first_held]["hips"][1]
    if clip_source.get("hips_height_line", False) and len(frames) > 1:
        first, last = frames[0]["hips"][1], frames[-1]["hips"][1]
        for index, frame in enumerate(frames):
            frame["hips"][1] = round(first + (last - first) * index / (len(frames) - 1), 5)


def build_clip(motion: HumanoidMotion, clip_source: dict, mannequin: Mannequin) -> dict:
    start, end = choose_frames(motion, clip_source)
    yaws = unwrapped_yaws(motion)[start : end + 1]
    mean_yaw = sum(yaws) / len(yaws)
    turn_motion(motion, -mean_yaw + math.radians(clip_source.get("face_yaw_deg", 0.0)))
    raise_torso(motion, math.radians(clip_source.get("raise_torso_deg", 0.0)))
    poses = ClipPoses(
        hips=[list(position) for position in motion.hips[start : end + 1]],
        rotations=[local_deltas(deltas) for deltas in motion.deltas[start : end + 1]],
    )
    travel = v_sub(poses.hips[-1], poses.hips[0])
    duration = poses.span / motion.fps
    velocity = [travel[0] / duration, 0.0, travel[2] / duration] if duration > 0.0 else [0.0, 0.0, 0.0]
    loop = clip_source.get("loop", True)
    in_place = clip_source.get("in_place", True)
    move_to_origin(poses.hips, in_place)
    if loop and poses.span > 0:
        close_loop(poses, in_place)
    if loop and poses.span > 1 and clip_source.get("align_gait", clip_source.get("find_loop", True)):
        start_at_left_strike(poses, motion, start, clip_source.get("travel", [0.0, 1.0]))
    if "hips_offset_m" in clip_source:
        for position in poses.hips:
            position[1] += clip_source["hips_offset_m"]
    if clip_source.get("ground_feet", False):
        ground_feet(poses.hips, poses.rotations, mannequin, motion.fps, velocity)
    if clip_source.get("rest_on_ground", False):
        rest_on_ground(poses.hips, poses.rotations, mannequin, motion.fps)
    if clip_source.get("relax_stance", False):
        relax_stance(poses.hips, poses.rotations, mannequin, motion.fps)
    to_normalized = STANDING_HIPS_NORMALIZED / mannequin.pelvis_height_m
    frames = [
        {
            "hips": [round(value * to_normalized, 5) for value in position],
            "rotations": {bone: [round(component, 5) for component in rotations[bone]] for bone in HUMANOID_ORDER},
        }
        for position, rotations in zip(poses.hips, poses.rotations, strict=True)
    ]
    shape_hips_height(frames, clip_source, motion.fps)
    return {
        "name": clip_source["name"],
        "source": clip_source["source_label"],
        "license": clip_source["license"],
        "fps": motion.fps * clip_source.get("speed", 1.0),
        "loop": loop,
        "speed_mps": round(math.hypot(velocity[0], velocity[2]), 4),
        "velocity_mps": [round(velocity[0], 4), round(velocity[2], 4)],
        "frames": frames,
    }


def repeat_loop(clip: dict, duration_sec: float, mannequin: Mannequin) -> dict:
    """A looping in-place clip played over and over for about duration_sec (at least twice) as one take that travels at
    the clip's velocity: a motion matching database searches takes, and a short loop alone has too few frames."""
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
        take = read_bvh(path, fps)
        if "standing_file" in entry:
            take.rest_rotation = read_bvh(base_directory / entry["standing_file"], fps).frame_rotation[0]
        return take
    if path.suffix.lower() == ".amc":
        return read_asf_amc(base_directory / entry["skeleton"], path, entry["source_fps"], fps)
    return read_glb_take(path, entry["animation"], fps)


def main() -> None:
    repo_root = pathlib.Path(__file__).resolve().parents[2]
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(repo_root / "scripts" / "content"))
    from downloads_directory import downloads_directory  # noqa: PLC0415

    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument(
        "--spec", type=pathlib.Path, default=repo_root / "scripts" / "content" / "humanoid_clip_sources.json"
    )
    parser.add_argument("--downloads", type=pathlib.Path, default=downloads_directory())
    parser.add_argument("--out", type=pathlib.Path, default=pathlib.Path(__file__).with_name("mpfb2_human_clips"))
    parser.add_argument("--only", nargs="*", default=None, help="clip names to convert (default: all)")
    parser.add_argument("--list", action="store_true", help="print the source skeleton mapping and animations")
    args = parser.parse_args()

    clip_source = json.loads(args.spec.read_text(encoding="utf-8"))
    mannequin = Mannequin(repo_root / "engine/content" / "models" / "mpfb2_human" / "mpfb2_human.glb")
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
        motion = retarget(
            take,
            mannequin,
            match_lean=entry.get("match_torso_lean", False),
            straight_neck=entry.get("straight_neck", False),
        )
        bent_back_deg = neck_bent_back_deg(motion)
        if "straight_neck" not in entry and bent_back_deg > MAX_NECK_BENT_BACK_DEG:
            raise SystemExit(
                f"{entry['name']}: the neck is bent back {bent_back_deg:.0f} deg against the chest on average. "
                'Look at the clip with "straight_neck": true in its entry and keep it if the head is level then; '
                "set false if the actor really holds the head like that."
            )
        if "smooth_arms_hz" in entry:
            smooth_arms_and_head(motion, entry["smooth_arms_hz"])
        clip = build_clip(motion, entry, mannequin)
        if "repeat_sec" in entry:
            clip = repeat_loop(clip, entry["repeat_sec"], mannequin)
        clips = [clip, mirror_clip(clip)] if entry.get("mirror", False) else [clip]
        for built in clips:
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
