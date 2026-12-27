#!/usr/bin/env python3
"""Converts a MikuMikuDance .pmx model into an engine-ready glTF 2.0 + `.cook.json` sidecar.

LOCAL-ONLY TOOL: most MMD models forbid redistribution. Point --output at an
ignored path (`content/local/models/<asset>/converted/`) and never commit the results.

What it produces:
  <name>.gltf / <name>.bin   skinned mesh (one primitive per PMX material), vertex morph targets
                             (sparse), COLOR_0 alpha = PMX per-vertex edge scale (outline width),
                             humanoid joints renamed to VRM-style names for HumanoidAutoMapper,
                             and a `VRMC_springBone` extension built from the MMD rigid bodies
                             (dynamic bodies -> spring chains with `extras.plana.maxAngle` / `rigid` from the
                             joint limits, kinematic bodies -> colliders per collision group), or from
                             hair / skirt bone name prefixes when the model has no dynamic bodies
  tex_<n>.<ext>              textures copied under ASCII names (BMP / TGA converted to PNG)
  <name>.gltf.cook.json      Toon shading + part roles + outline options per material, plus an
                             `mmd` summary (table sizes) of the rig data below

MMD rig data (consumed by the cooker / MMD IK, append bones, and rigid -> SpringBone work):
  every bone node            extras.mmd = {name, name_en, index}: the original (Japanese) bone name
  glTF root extras.mmd       bones (deform layer, after-physics flag), IK chains with per-link angle
                             limits, append ("付与") bones, rigid bodies, joints, and a morph name
                             table (vertex morph -> mesh target index; group morphs expanded into
                             target weights). Bones and morphs carry `name_sjis` (CP932 hex), the
                             bytes VMD motions address them by (the cooker matches VMD keys on it).
                             Bone references are glTF node indices; positions, rotations, and limits
                             are already in the engine frame (see below).

Conventions: PMX is left-handed (+Y up, model faces -Z, ~0.08 m per unit). Output is glTF
right-handed, +Z forward, meters (Z negated, triangle winding flipped). Mirroring Z conjugates
rotations, so Euler angles keep their order with X and Y negated, (x, y, z, w) quaternions become
(-x, -y, z, w), and X / Y angle ranges [min, max] become [-max, -min]. Rigid body and joint Euler
angles keep MMD's order R = Ry * Rx * Rz. Spring constants stay in MMD units.

Usage:
  python scripts/content/convert_pmx_to_gltf.py --input <model.pmx> --output <dir> --name <ascii_name>
"""

import argparse
import json
import math
import os
import shutil
import struct
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bmp_tga_to_png  # noqa: E402
from pmx_reader import (  # noqa: E402
    MORPH_BONE,
    MORPH_FLIP,
    MORPH_GROUP,
    MORPH_MATERIAL,
    MORPH_VERTEX,
    read_pmx,
)

MMD_UNIT_TO_METERS = 0.08

# MMD standard bone names -> VRM humanoid names recognized by the cooker's HumanoidAutoMapper.
HUMANOID_BONE_NAMES = {
    "腰": "Hips",
    "上半身": "Spine",
    "上半身3": "Chest",
    "上半身2": "UpperChest",
    "首": "Neck",
    "頭": "Head",
    "左目": "LeftEye",
    "右目": "RightEye",
    "左肩": "LeftShoulder",
    "左腕": "LeftUpperArm",
    "左ひじ": "LeftLowerArm",
    "左手首": "LeftHand",
    "右肩": "RightShoulder",
    "右腕": "RightUpperArm",
    "右ひじ": "RightLowerArm",
    "右手首": "RightHand",
    "左足": "LeftUpperLeg",
    "左ひざ": "LeftLowerLeg",
    "左足首": "LeftFoot",
    "左つま先": "LeftToes",
    "右足": "RightUpperLeg",
    "右ひざ": "RightLowerLeg",
    "右足首": "RightFoot",
    "右つま先": "RightToes",
}
FINGER_NAMES = {
    "親指０": "ThumbMetacarpal",
    "親指１": "ThumbProximal",
    "親指２": "ThumbDistal",
    "人指１": "IndexProximal",
    "人指２": "IndexIntermediate",
    "人指３": "IndexDistal",
    "中指１": "MiddleProximal",
    "中指２": "MiddleIntermediate",
    "中指３": "MiddleDistal",
    "薬指１": "RingProximal",
    "薬指２": "RingIntermediate",
    "薬指３": "RingDistal",
    "小指１": "LittleProximal",
    "小指２": "LittleIntermediate",
    "小指３": "LittleDistal",
}
for _side_jp, _side_en in (("左", "Left"), ("右", "Right")):
    for _jp, _en in FINGER_NAMES.items():
        HUMANOID_BONE_NAMES[_side_jp + _jp] = _side_en + _en

ROLE_KEYWORDS = [
    ("Brow", ("睫", "眉", "二重", "まつ", "まゆ")),
    ("Eye", ("白目", "瞳", "目", "眼", "eye")),
    ("Skin", ("口", "舌", "齿", "歯", "肌", "skin")),
    ("Hair", ("髮", "髪", "发", "hair")),
    ("Face", ("颜", "顔", "脸", "face")),
]
PARALLAX_EXACT_NAMES = ("目", "瞳")
BLEND_NAME_KEYWORDS = ("瞳光", "目影", "ハイライト")
SPRING_PROFILES = [
    ("Ext_Hair", 1.4, 0.06, 0.45, 0.012, "head"),
    ("QF", 1.6, 0.04, 0.50, 0.010, "head"),
    ("Ext_Earring", 0.6, 0.35, 0.30, 0.008, "head"),
    ("Q_", 1.8, 0.30, 0.60, 0.006, "legs"),
]


# The MMD mirror below matches the cooker's tools/cooker/include/plana/cooker/SourceConventions.h; the known answers
# in tests/scripts/test_pmx_converter.py (SourceConventionTest) and tests/cooker/TestSourceConventions.cpp agree.
def to_gltf_vector(v, scale=MMD_UNIT_TO_METERS):
    return (v[0] * scale, v[1] * scale, -v[2] * scale)


def sjis_hex(name):
    """CP932 (MMD's Shift-JIS) bytes of a name as hex: VMD motions address bones and morphs by these bytes."""
    return name.encode("cp932", errors="replace").hex()


def mirror_euler(r):
    return (-r[0], -r[1], r[2])


def mirror_quaternion(q):
    return (-q[0], -q[1], q[2], q[3])


def mirror_angle_range(low, high):
    """Rotation limits (radians) for the Z-mirrored frame: X and Y ranges flip, Z keeps its range."""
    return [-high[0], -high[1], low[2]], [-low[0], -low[1], high[2]]


def mirror_translation_range(low, high, scale=MMD_UNIT_TO_METERS):
    return ([low[0] * scale, low[1] * scale, -high[2] * scale], [high[0] * scale, high[1] * scale, -low[2] * scale])


RIGID_SHAPES = ("sphere", "box", "capsule")
RIGID_MODES = ("kinematic", "dynamic", "dynamic_bone_aligned")


def expand_group_morph(model, morph_index, target_of_morph, weight=1.0, stack=()):
    """Flattens a group morph (nested groups included) into {mesh target index: weight}."""
    weights = {}
    if morph_index in stack:  # Malformed cyclic groups contribute nothing past the cycle.
        return weights
    for child, ratio in model.morphs[morph_index].group_offsets:
        if not 0 <= child < len(model.morphs):
            continue
        child_morph = model.morphs[child]
        if child_morph.kind == MORPH_GROUP:
            nested = expand_group_morph(model, child, target_of_morph, weight * ratio, stack + (morph_index,))
            for target, value in nested.items():
                weights[target] = weights.get(target, 0.0) + value
        elif child in target_of_morph:
            target = target_of_morph[child]
            weights[target] = weights.get(target, 0.0) + weight * ratio
    return weights


def rounded(values, digits=6):
    return [round(value, digits) for value in values]


def node_or_none(node_of_bone, bone_index):
    return node_of_bone[bone_index] if 0 <= bone_index < len(node_of_bone) else None


def rig_bone(bone, node):
    return {
        "node": node,
        "name": bone.name,
        "name_sjis": sjis_hex(bone.name),
        "layer": bone.layer,
        "after_physics": bone.after_physics,
    }


def rig_ik_chain(bone, node, node_of_bone):
    links = []
    for link in bone.ik.links:
        entry = {"node": node_or_none(node_of_bone, link.bone)}
        if link.has_limit:
            low, high = mirror_angle_range(link.limit_min, link.limit_max)
            entry["limit_min"], entry["limit_max"] = rounded(low), rounded(high)
        links.append(entry)
    return {
        "node": node,
        "name": bone.name,
        "target": node_or_none(node_of_bone, bone.ik.target),
        "loop_count": bone.ik.loop_count,
        "limit_angle": round(bone.ik.limit_angle, 6),
        "links": links,
    }


def rig_append_bone(bone, node, node_of_bone):
    return {
        "node": node,
        "name": bone.name,
        "source": node_of_bone[bone.append_parent],
        "ratio": round(bone.append_ratio, 6),
        "rotation": bone.append_rotation,
        "translation": bone.append_translation,
        "local": bone.append_local,
    }


def rigid_shape(body):
    return RIGID_SHAPES[body.shape] if 0 <= body.shape < len(RIGID_SHAPES) else "sphere"


def rig_rigid_body(body, node):
    shape = rigid_shape(body)
    used_size = body.size[: {"sphere": 1, "capsule": 2, "box": 3}[shape]]
    return {
        "name": body.name,
        "node": node,
        "group": body.group,
        "collides_with": [group for group in range(16) if body.collision_mask & (1 << group)],
        "shape": shape,
        "size": rounded(component * MMD_UNIT_TO_METERS for component in used_size),
        "position": rounded(to_gltf_vector(body.position)),
        "rotation": rounded(mirror_euler(body.rotation)),
        "mass": body.mass,
        "linear_damping": body.linear_damping,
        "angular_damping": body.angular_damping,
        "restitution": body.restitution,
        "friction": body.friction,
        "mode": RIGID_MODES[body.mode] if 0 <= body.mode < len(RIGID_MODES) else "dynamic",
    }


def rig_joint(joint):
    move_low, move_high = mirror_translation_range(joint.translation_min, joint.translation_max)
    turn_low, turn_high = mirror_angle_range(joint.rotation_min, joint.rotation_max)
    return {
        "name": joint.name,
        "rigid_a": joint.rigid_a,
        "rigid_b": joint.rigid_b,
        "position": rounded(to_gltf_vector(joint.position)),
        "rotation": rounded(mirror_euler(joint.rotation)),
        "translation_min": rounded(move_low),
        "translation_max": rounded(move_high),
        "rotation_min": rounded(turn_low),
        "rotation_max": rounded(turn_high),
        "spring_translation": rounded(joint.spring_translation),
        "spring_rotation": rounded(joint.spring_rotation),
    }


def rig_morph(model, index, node_of_bone, target_of_morph):
    morph = model.morphs[index]
    entry = {
        "name": morph.name,
        "name_sjis": sjis_hex(morph.name),
        "name_en": morph.name_en,
        "panel": morph.panel,
        "kind": morph.kind_name,
    }
    if index in target_of_morph:
        entry["target"] = target_of_morph[index]
        return entry
    if morph.kind == MORPH_GROUP:
        expanded = expand_group_morph(model, index, target_of_morph)
        entry["target_weights"] = {str(target): round(weight, 6) for target, weight in sorted(expanded.items())}
    if morph.kind in (MORPH_GROUP, MORPH_FLIP):
        entry["members"] = [{"morph": child, "ratio": round(ratio, 6)} for child, ratio in morph.group_offsets]
    elif morph.kind == MORPH_BONE:
        entry["bones"] = [
            {
                "node": node_or_none(node_of_bone, offset.bone),
                "translation": rounded(to_gltf_vector(offset.translation)),
                "rotation": rounded(mirror_quaternion(offset.rotation)),
            }
            for offset in morph.bone_offsets
        ]
    elif morph.kind == MORPH_MATERIAL:
        entry["materials"] = [
            {
                "material": offset.material,
                "operation": "add" if offset.operation == 1 else "multiply",
                "diffuse": rounded(offset.diffuse),
                "edge_color": rounded(offset.edge_color),
                "edge_size": round(offset.edge_size, 6),
            }
            for offset in morph.material_offsets
        ]
    return entry


def build_mmd_rig(model, node_of_bone, target_of_morph):
    """Model-level `extras.mmd`: everything MMD motion playback needs beyond the skinned mesh."""
    bones = list(zip(model.bones, node_of_bone, strict=True))
    return {
        "version": 1,
        "source": {"pmx_version": round(model.version, 2), "name": model.name, "name_en": model.name_en},
        "bones": [rig_bone(bone, node) for bone, node in bones],
        "ik": [rig_ik_chain(bone, node, node_of_bone) for bone, node in bones if bone.ik is not None],
        "append": [
            rig_append_bone(bone, node, node_of_bone)
            for bone, node in bones
            if (bone.append_rotation or bone.append_translation) and 0 <= bone.append_parent < len(model.bones)
        ],
        "rigid_bodies": [rig_rigid_body(body, node_or_none(node_of_bone, body.bone)) for body in model.rigid_bodies],
        "joints": [rig_joint(joint) for joint in model.joints],
        "morphs": [rig_morph(model, index, node_of_bone, target_of_morph) for index in range(len(model.morphs))],
    }


def summarize_mmd_rig(rig):
    return {
        name: len(rig[key])
        for name, key in (
            ("Bones", "bones"),
            ("Ik", "ik"),
            ("Append", "append"),
            ("RigidBodies", "rigid_bodies"),
            ("Joints", "joints"),
            ("Morphs", "morphs"),
        )
    }


def infer_role(material_name):
    lowered = material_name.lower()
    for role, keywords in ROLE_KEYWORDS:
        if any(keyword in lowered for keyword in keywords):
            return role
    return "Cloth"


def png_has_alpha(path):
    try:
        with open(path, "rb") as handle:
            header = handle.read(26)
        return header[:8] == b"\x89PNG\r\n\x1a\n" and header[25] in (4, 6)
    except OSError:
        return False


GLTF_UNSIGNED_SHORT = 5123
GLTF_UNSIGNED_INT = 5125
GLTF_FLOAT = 5126
GLTF_ARRAY_BUFFER = 34962
GLTF_ELEMENT_ARRAY_BUFFER = 34963


class BinaryBuilder:
    def __init__(self):
        self.data = bytearray()
        self.views = []
        self.accessors = []

    def add_view(self, payload, target=None):
        while len(self.data) % 4 != 0:
            self.data.append(0)
        view = {"buffer": 0, "byteOffset": len(self.data), "byteLength": len(payload)}
        if target is not None:
            view["target"] = target
        self.views.append(view)
        self.data.extend(payload)
        return len(self.views) - 1

    def add_accessor(self, payload, component_type, count, accessor_type, target=None, extra=None):
        accessor = {
            "bufferView": self.add_view(payload, target),
            "componentType": component_type,
            "count": count,
            "type": accessor_type,
        }
        if extra:
            accessor.update(extra)
        self.accessors.append(accessor)
        return len(self.accessors) - 1

    def add_sparse_vec3(self, count, indices, values):
        """Zero-initialized VEC3 accessor with sparse overrides (morph target deltas)."""
        accessor = {"componentType": GLTF_FLOAT, "count": count, "type": "VEC3"}
        if indices:
            index_view = self.add_view(struct.pack(f"<{len(indices)}I", *indices))
            value_view = self.add_view(b"".join(struct.pack("<3f", *value) for value in values))
            accessor["sparse"] = {
                "count": len(indices),
                "indices": {"bufferView": index_view, "componentType": GLTF_UNSIGNED_INT},
                "values": {"bufferView": value_view},
            }
        mins = [min([0.0] + [value[i] for value in values]) for i in range(3)]
        maxs = [max([0.0] + [value[i] for value in values]) for i in range(3)]
        accessor["min"], accessor["max"] = mins, maxs
        self.accessors.append(accessor)
        return len(self.accessors) - 1


# Rigid body -> SpringBone mapping heuristics (tune on real models; MMD units are not physical).
RIGID_SPRING_GRAVITY = 0.25
RIGID_SPRING_MIN_STIFFNESS = 0.5
RIGID_SPRING_MAX_STIFFNESS = 4.0
RIGID_SPRING_STIFFNESS_PER_UNIT = 0.01  # per unit of mean |spring_rotation|
# Joints whose rotation range is below this (radians) are "locked" in MMD. Bullet still lets them flex a little (its
# constraints are soft, and authors hang heavy bodies at the root so whole skirts and hair strands sway), so by default
# a locked joint swings within a small cone, carried by inertia alone (no gravity: the mass gradient keeps MMD skirts
# from sagging). With --rigid-locked-joints it is `extras.plana.rigid` instead: the previous swinging joint carries
# the bone rigidly, and a chain locked all the way down becomes a rod that only colliders move.
RIGID_SPRING_LOCKED_ANGLE = 1.0e-4
RIGID_SPRING_LOCKED_FLEX_ANGLE = math.radians(6.0)
RIGID_SPRING_LOCKED_STIFFNESS = 1.0


def euler_yxz_rotate(rotation, vector):
    """Rotates vector by MMD's rigid body Euler angles (R = Ry * Rx * Rz), in the PMX frame."""
    rx, ry, rz = rotation
    x, y, z = vector
    x, y = x * math.cos(rz) - y * math.sin(rz), x * math.sin(rz) + y * math.cos(rz)
    y, z = y * math.cos(rx) - z * math.sin(rx), y * math.sin(rx) + z * math.cos(rx)
    x, z = x * math.cos(ry) + z * math.sin(ry), -x * math.sin(ry) + z * math.cos(ry)
    return (x, y, z)


def rigid_hit_radius(body):
    shape = rigid_shape(body)
    radius = min(body.size) if shape == "box" else body.size[0]
    return round(max(0.0, radius) * MMD_UNIT_TO_METERS, 6)


def rigid_collider_segment(body):
    """Kinematic rigid body as a (head, tail, radius) sphere-swept segment in PMX model space."""
    shape = rigid_shape(body)
    center = tuple(body.position)
    if shape == "sphere":
        return center, center, body.size[0]
    if shape == "capsule":
        radius, half = body.size[0], body.size[1] * 0.5
        axis = euler_yxz_rotate(body.rotation, (0.0, 1.0, 0.0))
    else:
        order = sorted(range(3), key=lambda i: body.size[i], reverse=True)
        radius = body.size[order[1]]
        half = max(0.0, body.size[order[0]] - radius)
        local = [0.0, 0.0, 0.0]
        local[order[0]] = 1.0
        axis = euler_yxz_rotate(body.rotation, tuple(local))
    head = tuple(center[i] - axis[i] * half for i in range(3))
    tail = tuple(center[i] + axis[i] * half for i in range(3))
    return head, tail, radius


def rigid_collider_shape(segment, bone_position):
    """VRMC_springBone collider shape for a collider segment, offsets in the bone node's space."""
    head, tail, radius = segment

    def local(point):
        return [round(v, 6) for v in to_gltf_vector(tuple(point[i] - bone_position[i] for i in range(3)))]

    if head == tail:
        return {"sphere": {"offset": local(head), "radius": round(radius * MMD_UNIT_TO_METERS, 6)}}
    return {"capsule": {"offset": local(head), "radius": round(radius * MMD_UNIT_TO_METERS, 6), "tail": local(tail)}}


def rigid_joint_locked(joint):
    """True when the PMX joint holding a body allows no rotation, so the body cannot swing."""
    if joint is None:
        return False
    return max(abs(v) for v in tuple(joint.rotation_min) + tuple(joint.rotation_max)) < RIGID_SPRING_LOCKED_ANGLE


def rigid_joint_params(body, joint, rigid_locked_joints=False):
    """SpringBone joint parameters for one dynamic rigid body and the PMX joint that holds it."""
    stiffness = RIGID_SPRING_MIN_STIFFNESS
    gravity = RIGID_SPRING_GRAVITY
    max_angle = 0.0
    rigid = False
    if joint is not None:
        spring = sum(abs(v) for v in joint.spring_rotation) / 3.0
        stiffness = min(
            RIGID_SPRING_MAX_STIFFNESS, RIGID_SPRING_MIN_STIFFNESS + spring * RIGID_SPRING_STIFFNESS_PER_UNIT
        )
        reach = max(abs(v) for v in tuple(joint.rotation_min) + tuple(joint.rotation_max))
        if rigid_joint_locked(joint):
            if rigid_locked_joints:
                rigid = True
            else:
                max_angle = RIGID_SPRING_LOCKED_FLEX_ANGLE
                stiffness = RIGID_SPRING_LOCKED_STIFFNESS
                gravity = 0.0
        elif reach < math.pi:
            max_angle = reach
    params = {
        "hitRadius": rigid_hit_radius(body),
        "stiffness": round(stiffness, 6),
        "gravityPower": gravity,
        "gravityDir": [0.0, -1.0, 0.0],
        # Bullet's per-second damping in [0, 1) -> SpringBone drag; MMD hair (~0.99) lands near 0.7.
        "dragForce": round(min(0.95, max(0.05, 0.2 + 0.5 * body.angular_damping)), 6),
    }
    if rigid:
        params["extras"] = {"plana": {"rigid": True}}
    elif max_angle > 0.0:
        params["extras"] = {"plana": {"maxAngle": round(max_angle, 6)}}
    return params


def children_of_bones(bones):
    """{bone index: its children}; the roots are the children of their stored parent, -1."""
    children = {}
    for index, bone in enumerate(bones):
        children.setdefault(bone.parent, []).append(index)
    return children


def split_into_chains(first_bone, next_bones):
    """The bone tree below first_bone as chains: each goes on with the first of next_bones(bone), the others start
    chains of their own, listed after it."""
    chain = [first_bone]
    branches = []
    while following := next_bones(chain[-1]):
        branches.append(following[1:])
        chain.append(following[0])
    chains = [chain]
    for siblings in reversed(branches):  # the branches nearest the tip first
        for branch in siblings:
            chains += split_into_chains(branch, next_bones)
    return chains


def first_joint_of_bodies(model):
    """{body index: the PMX joint that holds it}. A joint holds its second body, or its first when the second one
    already has a joint."""
    joint_of_body = {}
    for joint in model.joints:
        for body_index in (joint.rigid_b, joint.rigid_a):
            if 0 <= body_index < len(model.rigid_bodies) and body_index not in joint_of_body:
                joint_of_body[body_index] = joint
                break
    return joint_of_body


def find_rigid_chains(model, body_of_bone):
    """Chains of the bones that dynamic bodies move, each with its last bone's first child as the swinging tail."""
    children = children_of_bones(model.bones)

    def moved_children(bone_index):
        return [child for child in children.get(bone_index, []) if child in body_of_bone]

    chains = []
    for bone_index in sorted(body_of_bone):
        if model.bones[bone_index].parent not in body_of_bone:
            chains += split_into_chains(bone_index, moved_children)
    # The first child (MMD's "先" end bone) becomes the swinging tail of the last dynamic bone.
    return [chain + children.get(chain[-1], [])[:1] for chain in chains]


def find_held_bodies(chains, body_of_bone, joint_of_body):
    """Bodies of the chains whose every joint has no rotation range: such a chain never swings, the solver holds it on
    its animated pose (a locked rod)."""
    held = set()
    for chain in chains:
        bodies = [body_of_bone[bone_index] for bone_index in chain if bone_index in body_of_bone]
        if all(rigid_joint_locked(joint_of_body.get(body_index)) for body_index in bodies):
            held.update(bodies)
    return held


def build_rigid_colliders(model, node_of_bone, held_bodies):
    """One collider per bone-following or held body. Returns them and {collision group: its colliders}."""
    colliders = []
    colliders_of_group = {}
    for index, body in enumerate(model.rigid_bodies):
        follows_bone = body.mode == 0 or index in held_bodies
        if not follows_bone or not 0 <= body.bone < len(model.bones):
            continue
        shape = rigid_collider_shape(rigid_collider_segment(body), model.bones[body.bone].position)
        colliders_of_group.setdefault(body.group, []).append(len(colliders))
        colliders.append({"node": node_of_bone[body.bone], "shape": shape})
    return colliders, colliders_of_group


def build_rigid_spring_extension(model, node_of_bone, joint_names, rigid_locked_joints=False):
    """Builds VRMC_springBone chains from the model's MMD physics: bones carried by dynamic rigid bodies
    become spring chains (radius, stiffness, drag, and swing limit from the body and its joint), and
    bone-following (kinematic) bodies become colliders grouped by MMD collision group."""
    body_of_bone = {}
    for index, body in enumerate(model.rigid_bodies):
        if body.mode in (1, 2) and 0 <= body.bone < len(model.bones):
            body_of_bone.setdefault(body.bone, index)
    if not body_of_bone:
        return None
    joint_of_body = first_joint_of_bodies(model)
    chains = find_rigid_chains(model, body_of_bone)
    # Held bodies also act as colliders for the chains MMD lets them hit (a coat over a skirt).
    held_bodies = find_held_bodies(chains, body_of_bone, joint_of_body)
    colliders, colliders_of_group = build_rigid_colliders(model, node_of_bone, held_bodies)
    group_order = sorted(colliders_of_group)

    springs = []
    for chain in chains:
        if len(chain) < 2:
            continue
        joints = []
        for bone_index in chain:
            body_index = body_of_bone.get(bone_index)
            if body_index is None:
                entry = {key: value for key, value in joints[-1].items() if key not in ("node", "extras")}
            else:
                entry = rigid_joint_params(
                    model.rigid_bodies[body_index], joint_of_body.get(body_index), rigid_locked_joints
                )
            joints.append({"node": node_of_bone[bone_index], **entry})
        spring = {"name": joint_names[chain[0]], "joints": joints}
        # Colliders that already overlap the chain at rest (MMD thigh bodies around a skirt) stay: the solver only
        # pushes out penetration beyond the bind-pose overlap.
        root_mask = model.rigid_bodies[body_of_bone[chain[0]]].collision_mask
        groups = [order for order, group in enumerate(group_order) if root_mask & (1 << group)]
        if groups:
            spring["colliderGroups"] = groups
        springs.append(spring)

    if not springs:
        return None
    collider_groups = [{"name": f"mmd_group_{group}", "colliders": colliders_of_group[group]} for group in group_order]
    return {"specVersion": "1.0", "colliders": colliders, "colliderGroups": collider_groups, "springs": springs}


def side_bones(model, joint, prefix):
    """The two bones a sideways joint ties together; None when a body follows its bone, a bone does not start with
    prefix, or one bone is the other's parent."""
    if not all(0 <= index < len(model.rigid_bodies) for index in (joint.rigid_a, joint.rigid_b)):
        return None
    bodies = (model.rigid_bodies[joint.rigid_a], model.rigid_bodies[joint.rigid_b])
    if any(body.mode == 0 or not 0 <= body.bone < len(model.bones) for body in bodies):
        return None
    first, second = bodies[0].bone, bodies[1].bone
    if not all(model.bones[bone].name.startswith(prefix) for bone in (first, second)):
        return None
    if model.bones[first].parent == second or model.bones[second].parent == first:
        return None
    return first, second


def link_side_strands(model, node_of_bone, extension, prefix):
    """Adds `extras.plana.sideJoints` where a PMX joint ties bones of two different chains together (the sideways
    joints of an MMD skirt): the solver then swings the strands together instead of letting a leg between them.
    Only bones whose name starts with `prefix` are linked: a loose coat flips up when its strands are tied."""
    chain_of_node, joint_of_node = {}, {}
    for index, spring in enumerate(extension["springs"]):
        for joint in spring["joints"]:
            chain_of_node[joint["node"]] = index
            joint_of_node[joint["node"]] = joint
    for joint in model.joints:
        tied = side_bones(model, joint, prefix)
        if tied is None:
            continue
        nodes = [node_of_bone[bone] for bone in tied]
        if any(node not in chain_of_node for node in nodes) or chain_of_node[nodes[0]] == chain_of_node[nodes[1]]:
            continue
        for node, side in (nodes, reversed(nodes)):
            sides = joint_of_node[node].setdefault("extras", {}).setdefault("plana", {}).setdefault("sideJoints", [])
            if side not in sides:
                sides.append(side)


def build_spring_extension(model, node_of_bone, joint_names, rigid_locked_joints=False):
    """MMD physics first (see build_rigid_spring_extension); models without dynamic rigid bodies fall back to
    hair / skirt style bone name prefixes."""
    rigid = build_rigid_spring_extension(model, node_of_bone, joint_names, rigid_locked_joints)
    if rigid is not None:
        return rigid
    return build_prefix_spring_extension(model, node_of_bone, joint_names)


def build_body_colliders(model, node_of_bone):
    """Head, neck, chest and thigh colliders of a humanoid MMD model, and {group: its colliders}."""
    bone_of_name = {bone.name: index for index, bone in enumerate(model.bones)}
    colliders = []
    groups = {}

    def add_collider(group, bone_name, shape):
        if bone_name in bone_of_name:
            groups.setdefault(group, []).append(len(colliders))
            colliders.append({"node": node_of_bone[bone_of_name[bone_name]], "shape": shape})

    add_collider("head", "頭", {"sphere": {"offset": [0.0, 0.075, 0.005], "radius": 0.088}})
    add_collider("head", "首", {"sphere": {"offset": [0.0, 0.0, 0.0], "radius": 0.045}})
    add_collider("head", "上半身2", {"sphere": {"offset": [0.0, 0.04, 0.0], "radius": 0.105}})
    for side in ("左", "右"):
        if side + "足" in bone_of_name and side + "ひざ" in bone_of_name:
            hip = model.bones[bone_of_name[side + "足"]].position
            knee = model.bones[bone_of_name[side + "ひざ"]].position
            tail = list(to_gltf_vector(tuple(knee[i] - hip[i] for i in range(3))))
            add_collider("legs", side + "足", {"capsule": {"offset": [0.0, 0.0, 0.0], "radius": 0.046, "tail": tail}})
    return colliders, groups


def build_prefix_spring_extension(model, node_of_bone, joint_names):
    """Builds VRMC_springBone chains from hair / skirt style bone name prefixes."""
    children = children_of_bones(model.bones)
    profile_of = [
        next((profile for profile in SPRING_PROFILES if bone.name.startswith(profile[0])), None) for bone in model.bones
    ]

    def spring_children(bone_index):
        return [child for child in children.get(bone_index, []) if profile_of[child] is not None]

    colliders, groups = build_body_colliders(model, node_of_bone)
    group_names = list(groups)
    springs = []
    for index, bone in enumerate(model.bones):
        starts_chain = profile_of[index] is not None and (bone.parent < 0 or profile_of[bone.parent] is None)
        if not starts_chain:
            continue
        _, stiffness, gravity, drag, hit_radius, group = profile_of[index]
        for chain in split_into_chains(index, spring_children):
            if len(chain) < 2:
                continue
            joint = {
                "hitRadius": hit_radius,
                "stiffness": stiffness,
                "gravityPower": gravity,
                "gravityDir": [0.0, -1.0, 0.0],
                "dragForce": drag,
            }
            spring = {
                "name": joint_names[chain[0]],
                "joints": [{"node": node_of_bone[bone_index], **joint} for bone_index in chain],
            }
            if group in group_names:
                spring["colliderGroups"] = [group_names.index(group)]
            springs.append(spring)

    if not springs:
        return None
    collider_groups = [{"name": name, "colliders": groups[name]} for name in group_names]
    return {"specVersion": "1.0", "colliders": colliders, "colliderGroups": collider_groups, "springs": springs}


def convert_texture(source, output_directory, index):
    """Copies one texture as tex_<index> in a format the cooker reads (BMP / TGA become PNG). Returns its file name."""
    extension = os.path.splitext(source)[1].lower()
    if extension in (".png", ".jpg", ".jpeg"):
        file_name = f"tex_{index}{extension}"
        shutil.copyfile(source, os.path.join(output_directory, file_name))
        return file_name
    if extension in (".bmp", ".tga"):
        file_name = f"tex_{index}.png"
        try:
            bmp_tga_to_png.convert_file(source, os.path.join(output_directory, file_name))
        except (IndexError, struct.error) as error:
            raise ValueError(str(error)) from error
        return file_name
    raise ValueError("not PNG, JPEG, BMP or TGA")


def convert_textures(model, source_directory, output_directory):
    """{PMX texture index: file name in output_directory} of the textures the materials show."""
    file_names = {}
    shown = {material.texture_index for material in model.materials}  # sphere / toon maps are not used yet
    for index, relative in enumerate(model.textures):
        if index not in shown:
            continue
        source = os.path.join(source_directory, relative.replace("\\", os.sep))
        if not os.path.isfile(source):
            print(f"warning: texture {relative} not found; materials using it get no texture", file=sys.stderr)
            continue
        try:
            file_names[index] = convert_texture(source, output_directory, index)
        except ValueError as error:
            print(f"warning: texture {relative} is left out: {error}", file=sys.stderr)
    return file_names


def name_joints(bones):
    """A unique ASCII node name per bone: the VRM humanoid name, the bone's own name, or mmd_<index>."""
    names = []
    used = set()
    for index, bone in enumerate(bones):
        name = HUMANOID_BONE_NAMES.get(bone.name)
        if name is None:
            name = bone.name if bone.name.isascii() and bone.name else f"mmd_{index}"
        while name in used:
            name = f"{name}_{index}"
        used.add(name)
        names.append(name)
    return names


def build_joint_nodes(bones, joint_names):
    """Node 0 is a synthetic root joint, node i + 1 is bone i."""
    nodes = [{"name": "MmdRoot", "children": []}]
    for index, bone in enumerate(bones):
        parent_position = bones[bone.parent].position if bone.parent >= 0 else (0.0, 0.0, 0.0)
        local = to_gltf_vector(tuple(bone.position[i] - parent_position[i] for i in range(3)))
        nodes.append(
            {
                "name": joint_names[index],
                "translation": list(local),
                "extras": {"mmd": {"name": bone.name, "name_en": bone.name_en, "index": index}},
            }
        )
    for index, bone in enumerate(bones):
        parent_node = nodes[bone.parent + 1] if bone.parent >= 0 else nodes[0]
        parent_node.setdefault("children", []).append(index + 1)
    return nodes


def pack_inverse_bind_matrices(bones):
    packed = bytearray(struct.pack("<16f", 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1))
    for bone in bones:
        x, y, z = to_gltf_vector(bone.position)
        packed += struct.pack("<16f", 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -x, -y, -z, 1)
    return bytes(packed)


def compact_triangles(source_indices):
    """The model vertices these triangles use, in order of first use, and the triangles as indices into that list."""
    vertices = []
    local_of_vertex = {}
    local_indices = []
    for triangle in range(0, len(source_indices) - 2, 3):
        a, b, c = source_indices[triangle : triangle + 3]
        for vertex in (a, c, b):  # flipped winding for the Z-negated right-handed frame
            if vertex not in local_of_vertex:
                local_of_vertex[vertex] = len(vertices)
                vertices.append(vertex)
            local_indices.append(local_of_vertex[vertex])
    return vertices, local_indices


def skin_weights(vertex, node_of_bone):
    """The four strongest (joint node, weight) pairs, summing to 1; the root joint when no bone carries the vertex."""
    pairs = [
        (node_of_bone[bone], weight)
        for bone, weight in zip(vertex.bones, vertex.weights, strict=False)
        if bone >= 0 and weight > 0.0
    ]
    pairs = sorted(pairs, key=lambda pair: -pair[1])[:4]
    total = sum(weight for _, weight in pairs)
    if total <= 1e-6:
        pairs, total = [(0, 1.0)], 1.0
    return [(joint, weight / total) for joint, weight in pairs] + [(0, 0.0)] * (4 - len(pairs))


def add_vertex_attributes(builder, vertices, node_of_bone):
    def add(component_type, struct_format, accessor_type, rows, extra=None):
        payload = b"".join(struct.pack(struct_format, *row) for row in rows)
        return builder.add_accessor(payload, component_type, len(vertices), accessor_type, GLTF_ARRAY_BUFFER, extra)

    positions = [to_gltf_vector(vertex.position) for vertex in vertices]
    bounds = {
        "min": [min(position[i] for position in positions) for i in range(3)],
        "max": [max(position[i] for position in positions) for i in range(3)],
    }
    skins = [skin_weights(vertex, node_of_bone) for vertex in vertices]
    # COLOR_0 alpha = PMX per-vertex edge scale -> CharacterOutlinePass width.
    colors = [(1.0, 1.0, 1.0, max(0.0, min(1.0, vertex.edge_scale))) for vertex in vertices]
    return {
        "POSITION": add(GLTF_FLOAT, "<3f", "VEC3", positions, bounds),
        "NORMAL": add(GLTF_FLOAT, "<3f", "VEC3", [to_gltf_vector(vertex.normal, 1.0) for vertex in vertices]),
        "TEXCOORD_0": add(GLTF_FLOAT, "<2f", "VEC2", [vertex.uv for vertex in vertices]),
        "COLOR_0": add(GLTF_FLOAT, "<4f", "VEC4", colors),
        "JOINTS_0": add(GLTF_UNSIGNED_SHORT, "<4H", "VEC4", [[joint for joint, _ in skin] for skin in skins]),
        "WEIGHTS_0": add(GLTF_FLOAT, "<4f", "VEC4", [[weight for _, weight in skin] for skin in skins]),
    }


def add_morph_target(builder, vertex_indices, delta_of_vertex):
    moved = [local for local, vertex in enumerate(vertex_indices) if vertex in delta_of_vertex]
    deltas = [to_gltf_vector(delta_of_vertex[vertex_indices[local]]) for local in moved]
    return {"POSITION": builder.add_sparse_vec3(len(vertex_indices), moved, deltas)}


def build_material(material, name, texture_index, texture_has_alpha):
    """The glTF material; texture_index is None for a material without a texture."""
    built = {
        "name": name,
        "pbrMetallicRoughness": {
            "baseColorFactor": list(material.diffuse),
            "metallicFactor": 0.0,
            "roughnessFactor": 0.75,
        },
        "doubleSided": material.double_sided,
    }
    if material.diffuse[3] < 0.99 or any(key in material.name for key in BLEND_NAME_KEYWORDS):
        built["alphaMode"] = "BLEND"
    elif texture_has_alpha:
        built["alphaMode"] = "MASK"
        built["alphaCutoff"] = 0.5
    if texture_index is not None:
        built["pbrMetallicRoughness"]["baseColorTexture"] = {"index": texture_index}
    return built


def build_cook_rule(material, built_material, role):
    """How the cooker shades the material: its part role, outline and eye parallax."""
    is_blend = built_material.get("alphaMode") == "BLEND"
    has_outline = material.has_edge and role not in ("Eye", "Brow") and not is_blend
    rule = {"Match": built_material["name"], "Role": role, "Outline": has_outline}
    if has_outline:
        rule["ToonParams"] = [round(max(0.2, min(2.0, material.edge_size * 1.6)), 3), 1.0, 1.0, 1.0]
        red, green, blue = material.edge_color[:3]
        if max(red, green, blue) > 0.02:
            rule["OutlineColor"] = [red, green, blue, 1.0]
    if role == "Eye" and material.name in PARALLAX_EXACT_NAMES:
        rule["EyeParallax"] = True
    return rule


class SkinnedMesh:
    """The glTF mesh of a model: one primitive per PMX material, with that material and its cook rule."""

    def __init__(self, model, node_of_bone, texture_files, texture_directory):
        self.model = model
        self.node_of_bone = node_of_bone
        self.texture_files = texture_files  # {PMX texture index: file name in texture_directory}
        self.texture_directory = texture_directory
        self.builder = BinaryBuilder()
        self.morphs = [morph for morph in model.morphs if is_mesh_morph(morph)]
        self.deltas_of_morphs = [dict(morph.vertex_offsets) for morph in self.morphs]
        self.primitives = []
        self.materials = []
        self.cook_rules = []
        self.images = []
        self.texture_of_file = {}
        self.report = []

    def add_materials(self, skip_materials):
        first = 0
        for index, material in enumerate(self.model.materials):
            source_indices = self.model.indices[first : first + material.index_count]
            first += material.index_count
            if material.index_count >= 3 and material.name not in skip_materials:
                self.add_material(index, material, source_indices)

    def add_material(self, index, material, source_indices):
        vertex_indices, local_indices = compact_triangles(source_indices)
        vertices = [self.model.vertices[vertex] for vertex in vertex_indices]
        primitive = {
            "attributes": add_vertex_attributes(self.builder, vertices, self.node_of_bone),
            "material": len(self.materials),
        }
        targets = [add_morph_target(self.builder, vertex_indices, deltas) for deltas in self.deltas_of_morphs]
        if targets:
            primitive["targets"] = targets
        primitive["indices"] = self.builder.add_accessor(
            struct.pack(f"<{len(local_indices)}I", *local_indices),
            GLTF_UNSIGNED_INT,
            len(local_indices),
            "SCALAR",
            GLTF_ELEMENT_ARRAY_BUFFER,
        )
        self.primitives.append(primitive)

        role = infer_role(material.name)
        texture_file = self.texture_files.get(material.texture_index)
        has_alpha = texture_file is not None and png_has_alpha(os.path.join(self.texture_directory, texture_file))
        built = build_material(
            material, f"pmx_mat_{index:02d}_{role}", self.texture_index(material.texture_index), has_alpha
        )
        rule = build_cook_rule(material, built, role)
        self.materials.append(built)
        self.cook_rules.append(rule)
        self.report.append(
            f"  mat {index:2d} {material.name:<8} -> {built['name']:<24} verts={len(vertices):5d} "
            f"tris={len(local_indices) // 3:5d} alpha={built.get('alphaMode', 'OPAQUE'):<6} outline={rule['Outline']}"
        )

    def texture_index(self, pmx_texture_index):
        """The glTF texture of a PMX texture, added on first use; None when the model has no file for it."""
        texture_file = self.texture_files.get(pmx_texture_index)
        if texture_file is None:
            return None
        if texture_file not in self.texture_of_file:
            self.texture_of_file[texture_file] = len(self.images)
            self.images.append({"uri": texture_file})
        return self.texture_of_file[texture_file]


def is_mesh_morph(morph):
    return morph.kind == MORPH_VERTEX and bool(morph.vertex_offsets)


def write_json(path, value, indent=None):
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        json.dump(value, handle, indent=indent, ensure_ascii=False)
        handle.write("\n")


def build_gltf(name, model, mesh, joint_names, inverse_bind_accessor):
    nodes = build_joint_nodes(model.bones, joint_names)
    mesh_json = {"name": name, "primitives": mesh.primitives}
    if mesh.morphs:
        mesh_json["weights"] = [0.0] * len(mesh.morphs)
        mesh_json["extras"] = {"targetNames": [morph.name for morph in mesh.morphs]}
    gltf = {
        "asset": {"version": "2.0", "generator": "PlanaEngine scripts/content/convert_pmx_to_gltf.py"},
        "scene": 0,
        "scenes": [{"name": name, "nodes": [0, len(nodes)]}],
        "nodes": [*nodes, {"name": name + "_mesh", "mesh": 0, "skin": 0}],
        "meshes": [mesh_json],
        "skins": [
            {
                "name": name + "_skin",
                "skeleton": 0,
                "joints": list(range(len(nodes))),
                "inverseBindMatrices": inverse_bind_accessor,
            }
        ],
        "materials": mesh.materials,
        "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
        "buffers": [{"uri": name + ".bin", "byteLength": len(mesh.builder.data)}],
        "bufferViews": mesh.builder.views,
        "accessors": mesh.builder.accessors,
    }
    if mesh.images:
        gltf["textures"] = [{"source": index, "sampler": 0} for index in range(len(mesh.images))]
        gltf["images"] = mesh.images
    return gltf


def print_summary(model, joint_names, mesh, spring_extension, mmd_rig):
    humanoid_count = len(set(joint_names) & set(HUMANOID_BONE_NAMES.values()))
    print(
        f"[convert_pmx_to_gltf] {model.name}: {len(model.vertices)} verts, {len(model.bones)} bones "
        f"({humanoid_count} humanoid), {len(mesh.morphs)} vertex morphs, {len(mesh.primitives)} primitives"
    )
    if spring_extension is not None:
        print(
            f"  springs: {len(spring_extension['springs'])} chains, "
            f"{sum(len(s['joints']) for s in spring_extension['springs'])} joints, "
            f"{len(spring_extension['colliders'])} colliders"
        )
    print("  mmd rig: " + ", ".join(f"{key} {count}" for key, count in summarize_mmd_rig(mmd_rig).items()))
    print("\n".join(mesh.report))


def convert(input_path, output_directory, name, skip_materials, rigid_locked_joints=False, link_strands=""):
    model = read_pmx(input_path)
    os.makedirs(output_directory, exist_ok=True)
    texture_files = convert_textures(model, os.path.dirname(os.path.abspath(input_path)), output_directory)
    joint_names = name_joints(model.bones)
    node_of_bone = [index + 1 for index in range(len(model.bones))]

    mesh = SkinnedMesh(model, node_of_bone, texture_files, output_directory)
    inverse_bind_accessor = mesh.builder.add_accessor(
        pack_inverse_bind_matrices(model.bones), GLTF_FLOAT, len(model.bones) + 1, "MAT4"
    )
    mesh.add_materials(skip_materials)
    gltf = build_gltf(name, model, mesh, joint_names, inverse_bind_accessor)

    spring_extension = build_spring_extension(model, node_of_bone, joint_names, rigid_locked_joints)
    if spring_extension is not None:
        if link_strands:
            link_side_strands(model, node_of_bone, spring_extension, link_strands)
        gltf["extensionsUsed"] = ["VRMC_springBone"]
        gltf["extensions"] = {"VRMC_springBone": spring_extension}

    mesh_morphs = [index for index, morph in enumerate(model.morphs) if is_mesh_morph(morph)]
    target_of_morph = {morph_index: target for target, morph_index in enumerate(mesh_morphs)}
    mmd_rig = build_mmd_rig(model, node_of_bone, target_of_morph)
    gltf["extras"] = {"Mmd": mmd_rig}

    output = os.path.join(output_directory, name)
    with open(output + ".bin", "wb") as handle:
        handle.write(bytes(mesh.builder.data))
    write_json(output + ".gltf", gltf)
    sidecar = {
        "OutlineNormals": True,
        "Materials": [{"Match": "*", "ShadingModel": "Toon"}, *mesh.cook_rules],
        "Mmd": summarize_mmd_rig(mmd_rig),
    }
    write_json(output + ".gltf.cook.json", sidecar, indent=2)
    print_summary(model, joint_names, mesh, spring_extension, mmd_rig)


def main():
    # The log names Japanese materials and bones; a console or pipe in a non-UTF-8 code page (cp949 on Korean
    # Windows) cannot encode them, so escape those characters instead of failing the conversion.
    sys.stdout.reconfigure(errors="backslashreplace")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--input", required=True, help="Source .pmx file")
    parser.add_argument("--output", required=True, help="Output directory (use an ignored content/local/models path)")
    parser.add_argument("--name", required=True, help="ASCII base name for the generated files")
    parser.add_argument("--skip-material", action="append", default=[], help="PMX material name to drop (repeatable)")
    parser.add_argument(
        "--link-strands",
        default="",
        metavar="BONE_PREFIX",
        help="Swing the strands of these bones that sideways MMD joints tie together (a skirt) as one sheet of cloth.",
    )
    parser.add_argument(
        "--rigid-locked-joints",
        action="store_true",
        help="Weld MMD joints with no rotation range instead of letting them flex a little",
    )
    args = parser.parse_args()
    convert(args.input, args.output, args.name, set(args.skip_material), args.rigid_locked_joints, args.link_strands)


if __name__ == "__main__":
    main()
