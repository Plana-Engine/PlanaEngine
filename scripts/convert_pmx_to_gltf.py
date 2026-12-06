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
  <name>.cook.json           Toon shading + part roles + outline options per material, plus an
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
  python scripts/convert_pmx_to_gltf.py --input <model.pmx> --output <dir> --name <ascii_name>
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
from pmx_reader import read_pmx  # noqa: E402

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

# Material name keywords (Japanese / Chinese) -> Toon part role. First match wins.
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
    # (bone-name prefix, stiffness, gravity power, drag, hit radius, collider group)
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
        if child_morph.kind == 0:
            nested = expand_group_morph(model, child, target_of_morph, weight * ratio, stack + (morph_index,))
            for target, value in nested.items():
                weights[target] = weights.get(target, 0.0) + value
        elif child in target_of_morph:
            target = target_of_morph[child]
            weights[target] = weights.get(target, 0.0) + weight * ratio
    return weights


def build_mmd_rig(model, node_of_bone, target_of_morph):
    """Model-level `extras.mmd`: everything MMD motion playback needs beyond the skinned mesh."""

    def node(bone_index):
        return node_of_bone[bone_index] if 0 <= bone_index < len(node_of_bone) else None

    def rounded(values, digits=6):
        return [round(value, digits) for value in values]

    bones = [
        {
            "node": node(index),
            "name": bone.name,
            "name_sjis": sjis_hex(bone.name),
            "layer": bone.layer,
            "after_physics": bone.after_physics,
        }
        for index, bone in enumerate(model.bones)
    ]

    ik_chains = []
    for index, bone in enumerate(model.bones):
        if bone.ik is None:
            continue
        links = []
        for link in bone.ik.links:
            entry = {"node": node(link.bone)}
            if link.has_limit:
                low, high = mirror_angle_range(link.limit_min, link.limit_max)
                entry["limit_min"], entry["limit_max"] = rounded(low), rounded(high)
            links.append(entry)
        ik_chains.append(
            {
                "node": node(index),
                "name": bone.name,
                "target": node(bone.ik.target),
                "loop_count": bone.ik.loop_count,
                "limit_angle": round(bone.ik.limit_angle, 6),
                "links": links,
            }
        )

    append = [
        {
            "node": node(index),
            "name": bone.name,
            "source": node(bone.append_parent),
            "ratio": round(bone.append_ratio, 6),
            "rotation": bone.append_rotation,
            "translation": bone.append_translation,
            "local": bone.append_local,
        }
        for index, bone in enumerate(model.bones)
        if (bone.append_rotation or bone.append_translation) and 0 <= bone.append_parent < len(model.bones)
    ]

    rigid_bodies = []
    for body in model.rigid_bodies:
        shape = RIGID_SHAPES[body.shape] if 0 <= body.shape < len(RIGID_SHAPES) else "sphere"
        size = [component * MMD_UNIT_TO_METERS for component in body.size]
        size = size[:1] if shape == "sphere" else size[:2] if shape == "capsule" else size
        rigid_bodies.append(
            {
                "name": body.name,
                "node": node(body.bone),
                "group": body.group,
                "collides_with": [group for group in range(16) if body.collision_mask & (1 << group)],
                "shape": shape,
                "size": rounded(size),
                "position": rounded(to_gltf_vector(body.position)),
                "rotation": rounded(mirror_euler(body.rotation)),
                "mass": body.mass,
                "linear_damping": body.linear_damping,
                "angular_damping": body.angular_damping,
                "restitution": body.restitution,
                "friction": body.friction,
                "mode": RIGID_MODES[body.mode] if 0 <= body.mode < len(RIGID_MODES) else "dynamic",
            }
        )

    joints = []
    for joint in model.joints:
        move_low, move_high = mirror_translation_range(joint.translation_min, joint.translation_max)
        turn_low, turn_high = mirror_angle_range(joint.rotation_min, joint.rotation_max)
        joints.append(
            {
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
        )

    morphs = []
    for index, morph in enumerate(model.morphs):
        entry = {
            "name": morph.name,
            "name_sjis": sjis_hex(morph.name),
            "name_en": morph.name_en,
            "panel": morph.panel,
            "kind": morph.kind_name,
        }
        if index in target_of_morph:
            entry["target"] = target_of_morph[index]
        elif morph.kind == 0:
            expanded = expand_group_morph(model, index, target_of_morph)
            entry["target_weights"] = {str(target): round(weight, 6) for target, weight in sorted(expanded.items())}
            entry["members"] = [{"morph": child, "ratio": round(ratio, 6)} for child, ratio in morph.group_offsets]
        elif morph.kind == 9:
            entry["members"] = [{"morph": child, "ratio": round(ratio, 6)} for child, ratio in morph.group_offsets]
        elif morph.kind == 2:
            entry["bones"] = [
                {
                    "node": node(offset.bone),
                    "translation": rounded(to_gltf_vector(offset.translation)),
                    "rotation": rounded(mirror_quaternion(offset.rotation)),
                }
                for offset in morph.bone_offsets
            ]
        elif morph.kind == 8:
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
        morphs.append(entry)

    return {
        "version": 1,
        "source": {"pmx_version": round(model.version, 2), "name": model.name, "name_en": model.name_en},
        "bones": bones,
        "ik": ik_chains,
        "append": append,
        "rigid_bodies": rigid_bodies,
        "joints": joints,
        "morphs": morphs,
    }


def summarize_mmd_rig(rig):
    return {key: len(rig[key]) for key in ("bones", "ik", "append", "rigid_bodies", "joints", "morphs")}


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
        accessor = {"componentType": 5126, "count": count, "type": "VEC3"}
        if indices:
            index_view = self.add_view(struct.pack(f"<{len(indices)}I", *indices))
            value_view = self.add_view(b"".join(struct.pack("<3f", *value) for value in values))
            accessor["sparse"] = {
                "count": len(indices),
                "indices": {"bufferView": index_view, "componentType": 5125},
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
    shape = RIGID_SHAPES[body.shape] if 0 <= body.shape < len(RIGID_SHAPES) else "sphere"
    radius = min(body.size) if shape == "box" else body.size[0]
    return round(max(0.0, radius) * MMD_UNIT_TO_METERS, 6)


def rigid_collider_segment(body):
    """Kinematic rigid body as a (head, tail, radius) sphere-swept segment in PMX model space."""
    shape = RIGID_SHAPES[body.shape] if 0 <= body.shape < len(RIGID_SHAPES) else "sphere"
    center = tuple(body.position)
    if shape == "sphere":
        return center, center, body.size[0]
    if shape == "capsule":
        radius, half = body.size[0], body.size[1] * 0.5
        axis = euler_yxz_rotate(body.rotation, (0.0, 1.0, 0.0))
    else:
        # Box -> capsule along its longest half extent, as thick as the second longest one.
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


def build_rigid_spring_extension(model, node_of_bone, joint_names, rigid_locked_joints=False):
    """Builds VRMC_springBone chains from the model's MMD physics: bones carried by dynamic rigid bodies
    become spring chains (radius, stiffness, drag, and swing limit from the body and its joint), and
    bone-following (kinematic) bodies become colliders grouped by MMD collision group."""
    bone_count = len(model.bones)
    dynamic_body_of_bone = {}
    for index, body in enumerate(model.rigid_bodies):
        if body.mode in (1, 2) and 0 <= body.bone < bone_count:
            dynamic_body_of_bone.setdefault(body.bone, index)
    if not dynamic_body_of_bone:
        return None
    joint_of_body = {}
    for joint in model.joints:
        for body_index in (joint.rigid_b, joint.rigid_a):
            if 0 <= body_index < len(model.rigid_bodies) and body_index not in joint_of_body:
                joint_of_body[body_index] = joint
                break

    children = {}
    for index, bone in enumerate(model.bones):
        children.setdefault(bone.parent, []).append(index)

    chains = []

    def walk(chain, index):
        chain = chain + [index]
        nexts = [child for child in children.get(index, []) if child in dynamic_body_of_bone]
        if not nexts:
            # The first child (MMD's "先" end bone) becomes the swinging tail of the last dynamic bone.
            tails = children.get(index, [])
            chains.append(chain + tails[:1])
            return
        walk(chain, nexts[0])
        for branch in nexts[1:]:
            walk([], branch)

    for bone_index in sorted(dynamic_body_of_bone):
        if model.bones[bone_index].parent not in dynamic_body_of_bone:
            walk([], bone_index)

    # A chain whose every joint has no rotation range never swings: the solver holds it on its animated pose (a
    # locked rod), so its bodies also act as colliders for the chains MMD lets them hit (a coat over a skirt).
    held_bodies = set()
    for chain in chains:
        bodies = [dynamic_body_of_bone[bone_index] for bone_index in chain if bone_index in dynamic_body_of_bone]
        if bodies and all(rigid_joint_locked(joint_of_body.get(body_index)) for body_index in bodies):
            held_bodies.update(bodies)

    colliders = []
    group_colliders = {}
    for index, body in enumerate(model.rigid_bodies):
        if (body.mode != 0 and index not in held_bodies) or not 0 <= body.bone < bone_count:
            continue
        segment = rigid_collider_segment(body)
        colliders.append(
            {"node": node_of_bone[body.bone], "shape": rigid_collider_shape(segment, model.bones[body.bone].position)}
        )
        group_colliders.setdefault(body.group, []).append(len(colliders) - 1)
    group_order = sorted(group_colliders)
    collider_groups = [{"name": f"mmd_group_{group}", "colliders": group_colliders[group]} for group in group_order]

    springs = []
    for chain in chains:
        if len(chain) < 2:
            continue
        joints = []
        for bone_index in chain:
            body_index = dynamic_body_of_bone.get(bone_index)
            if body_index is None:
                entry = {key: value for key, value in joints[-1].items() if key not in ("node", "extras")}
            else:
                entry = rigid_joint_params(
                    model.rigid_bodies[body_index], joint_of_body.get(body_index), rigid_locked_joints
                )
            joints.append({"node": node_of_bone[bone_index], **entry})
        root_body = model.rigid_bodies[dynamic_body_of_bone[chain[0]]]
        # Colliders that already overlap the chain at rest (MMD thigh bodies around a skirt) stay: the solver only
        # pushes out penetration beyond the bind-pose overlap.
        groups = [order for order, group in enumerate(group_order) if root_body.collision_mask & (1 << group)]
        spring = {"name": joint_names[chain[0]], "joints": joints}
        if groups:
            spring["colliderGroups"] = groups
        springs.append(spring)

    if not springs:
        return None
    return {"specVersion": "1.0", "colliders": colliders, "colliderGroups": collider_groups, "springs": springs}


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
        bodies = [model.rigid_bodies[i] for i in (joint.rigid_a, joint.rigid_b) if 0 <= i < len(model.rigid_bodies)]
        if len(bodies) < 2 or any(body.mode == 0 or not 0 <= body.bone < len(model.bones) for body in bodies):
            continue
        if not all(model.bones[body.bone].name.startswith(prefix) for body in bodies):
            continue
        # A branch of a chain is a chain of its own here, but still hangs from its parent bone.
        if model.bones[bodies[0].bone].parent == bodies[1].bone or model.bones[bodies[1].bone].parent == bodies[0].bone:
            continue
        nodes = [node_of_bone[body.bone] for body in bodies]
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


def build_prefix_spring_extension(model, node_of_bone, joint_names):
    """Builds VRMC_springBone chains from hair / skirt style bone name prefixes."""
    children = {}
    for index, bone in enumerate(model.bones):
        children.setdefault(bone.parent, []).append(index)

    def profile_of(index):
        name = model.bones[index].name
        for profile in SPRING_PROFILES:
            if name.startswith(profile[0]):
                return profile
        return None

    name_to_bone = {bone.name: index for index, bone in enumerate(model.bones)}
    colliders = []
    groups = {}

    def add_collider(group, bone_name, shape):
        if bone_name not in name_to_bone:
            return
        colliders.append({"node": node_of_bone[name_to_bone[bone_name]], "shape": shape})
        groups.setdefault(group, []).append(len(colliders) - 1)

    def bone_offset(from_name, to_name):
        a = model.bones[name_to_bone[from_name]].position
        b = model.bones[name_to_bone[to_name]].position
        return list(to_gltf_vector((b[0] - a[0], b[1] - a[1], b[2] - a[2])))

    add_collider("head", "頭", {"sphere": {"offset": [0.0, 0.075, 0.005], "radius": 0.088}})
    add_collider("head", "首", {"sphere": {"offset": [0.0, 0.0, 0.0], "radius": 0.045}})
    add_collider("head", "上半身2", {"sphere": {"offset": [0.0, 0.04, 0.0], "radius": 0.105}})
    for side in ("左", "右"):
        if side + "足" in name_to_bone and side + "ひざ" in name_to_bone:
            add_collider(
                "legs",
                side + "足",
                {
                    "capsule": {
                        "offset": [0.0, 0.0, 0.0],
                        "radius": 0.046,
                        "tail": bone_offset(side + "足", side + "ひざ"),
                    }
                },
            )
    # No pelvis collider: skirt chain roots sit inside the hips, so a hip sphere would push every
    # root joint outward and flip the whole skirt up. Thigh capsules alone keep cloth off the legs.

    group_names = list(groups.keys())
    collider_groups = [{"name": name, "colliders": groups[name]} for name in group_names]

    springs = []

    def walk(chain, index, profile):
        chain = chain + [index]
        nexts = [child for child in children.get(index, []) if profile_of(child) is not None]
        if not nexts:
            if len(chain) >= 2:
                springs.append((chain, profile))
            return
        walk(chain, nexts[0], profile)
        # A joint may belong to only one spring, so side branches start at the branch child itself
        # (single leaf helper bones then form 1-joint chains and are dropped below).
        for branch in nexts[1:]:
            walk([], branch, profile)

    for index, bone in enumerate(model.bones):
        profile = profile_of(index)
        if profile is None:
            continue
        if bone.parent >= 0 and profile_of(bone.parent) is not None:
            continue
        walk([], index, profile)

    spring_json = []
    for chain, profile in springs:
        _, stiffness, gravity, drag, hit_radius, group = profile
        entry = {
            "name": joint_names[chain[0]],
            "joints": [
                {
                    "node": node_of_bone[bone_index],
                    "hitRadius": hit_radius,
                    "stiffness": stiffness,
                    "gravityPower": gravity,
                    "gravityDir": [0.0, -1.0, 0.0],
                    "dragForce": drag,
                }
                for bone_index in chain
            ],
        }
        if group in group_names:
            entry["colliderGroups"] = [group_names.index(group)]
        spring_json.append(entry)

    if not spring_json:
        return None
    return {"specVersion": "1.0", "colliders": colliders, "colliderGroups": collider_groups, "springs": spring_json}


def convert(input_path, output_directory, name, skip_materials, rigid_locked_joints=False, link_strands=""):
    model = read_pmx(input_path)
    source_directory = os.path.dirname(os.path.abspath(input_path))
    os.makedirs(output_directory, exist_ok=True)

    # ---------------------------------------------------------------- textures (ASCII copies)
    texture_uris = {}
    diffuse_indices = {material.texture_index for material in model.materials}
    for index, relative in enumerate(model.textures):
        if index not in diffuse_indices:
            continue  # sphere / toon maps are not used yet
        source = os.path.join(source_directory, relative.replace("\\", os.sep))
        extension = os.path.splitext(source)[1].lower()
        if not os.path.isfile(source):
            print(f"warning: texture {relative} not found; materials using it get no texture", file=sys.stderr)
            continue
        if extension in (".png", ".jpg", ".jpeg"):
            uri = f"tex_{index}{extension}"
            shutil.copyfile(source, os.path.join(output_directory, uri))
            texture_uris[index] = (uri, source)
        elif extension in (".bmp", ".tga"):
            # The cooker reads PNG / JPEG only, so BMP / TGA (common in MMD models) become PNG.
            uri = f"tex_{index}.png"
            target = os.path.join(output_directory, uri)
            try:
                bmp_tga_to_png.convert_file(source, target)
            except (ValueError, IndexError, struct.error) as error:
                print(f"warning: texture {relative} could not be converted to PNG ({error})", file=sys.stderr)
                continue
            texture_uris[index] = (uri, target)

    # ---------------------------------------------------------------- skeleton
    joint_names = []
    used = set()
    for index, bone in enumerate(model.bones):
        joint = HUMANOID_BONE_NAMES.get(bone.name)
        if joint is None:
            joint = bone.name if bone.name.isascii() and bone.name else f"mmd_{index}"
        while joint in used:
            joint = f"{joint}_{index}"
        used.add(joint)
        joint_names.append(joint)

    nodes = [{"name": "MmdRoot", "children": []}]  # node 0 = synthetic root joint
    node_of_bone = [index + 1 for index in range(len(model.bones))]
    for index, bone in enumerate(model.bones):
        parent_position = model.bones[bone.parent].position if bone.parent >= 0 else (0.0, 0.0, 0.0)
        local = to_gltf_vector(tuple(bone.position[i] - parent_position[i] for i in range(3)))
        nodes.append(
            {
                "name": joint_names[index],
                "translation": list(local),
                "extras": {"mmd": {"name": bone.name, "name_en": bone.name_en, "index": index}},
            }
        )
    for index, bone in enumerate(model.bones):
        parent_node = nodes[node_of_bone[bone.parent]] if bone.parent >= 0 else nodes[0]
        parent_node.setdefault("children", []).append(node_of_bone[index])

    builder = BinaryBuilder()
    inverse_bind = bytearray(struct.pack("<16f", 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1))
    for bone in model.bones:
        world = to_gltf_vector(bone.position)
        inverse_bind += struct.pack("<16f", 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -world[0], -world[1], -world[2], 1)
    joint_count = len(model.bones) + 1
    inverse_bind_accessor = builder.add_accessor(bytes(inverse_bind), 5126, joint_count, "MAT4")

    # ---------------------------------------------------------------- materials / primitives
    vertex_morphs = [morph for morph in model.morphs if morph.kind == 1 and morph.vertex_offsets]
    target_of_morph = {}
    for index, morph in enumerate(model.morphs):
        if morph.kind == 1 and morph.vertex_offsets:
            target_of_morph[index] = len(target_of_morph)
    morph_lookup = []
    for morph in vertex_morphs:
        morph_lookup.append({vertex: delta for vertex, delta in morph.vertex_offsets})

    gltf_materials = []
    gltf_textures = []
    gltf_images = []
    image_index_of = {}
    primitives = []
    sidecar_rules = [{"match": "*", "shading_model": "Toon"}]
    report = []

    index_cursor = 0
    for material_index, material in enumerate(model.materials):
        first = index_cursor
        index_cursor += material.index_count
        if material.index_count < 3 or material.name in skip_materials:
            continue
        source_indices = model.indices[first : first + material.index_count]

        remap = {}
        order = []
        local_indices = []
        for triangle in range(0, len(source_indices) - 2, 3):
            a, b, c = source_indices[triangle : triangle + 3]
            for vertex in (a, c, b):  # flipped winding for the Z-negated right-handed frame
                if vertex not in remap:
                    remap[vertex] = len(order)
                    order.append(vertex)
                local_indices.append(remap[vertex])

        positions = [to_gltf_vector(model.vertices[v].position) for v in order]
        normals = [to_gltf_vector(model.vertices[v].normal, 1.0) for v in order]
        attributes = {
            "POSITION": builder.add_accessor(
                b"".join(struct.pack("<3f", *p) for p in positions),
                5126,
                len(order),
                "VEC3",
                34962,
                {
                    "min": [min(p[i] for p in positions) for i in range(3)],
                    "max": [max(p[i] for p in positions) for i in range(3)],
                },
            ),
            "NORMAL": builder.add_accessor(
                b"".join(struct.pack("<3f", *n) for n in normals), 5126, len(order), "VEC3", 34962
            ),
            "TEXCOORD_0": builder.add_accessor(
                b"".join(struct.pack("<2f", *model.vertices[v].uv) for v in order), 5126, len(order), "VEC2", 34962
            ),
        }
        # COLOR_0 alpha = PMX per-vertex edge scale -> CharacterOutlinePass width.
        attributes["COLOR_0"] = builder.add_accessor(
            b"".join(
                struct.pack("<4f", 1.0, 1.0, 1.0, max(0.0, min(1.0, model.vertices[v].edge_scale))) for v in order
            ),
            5126,
            len(order),
            "VEC4",
            34962,
        )

        joints = bytearray()
        weights = bytearray()
        for v in order:
            vertex = model.vertices[v]
            pairs = [
                (node_of_bone[bone], weight)
                for bone, weight in zip(vertex.bones, vertex.weights, strict=False)
                if bone >= 0 and weight > 0.0
            ]
            pairs = sorted(pairs, key=lambda pair: -pair[1])[:4]
            total = sum(weight for _, weight in pairs)
            if total <= 1e-6:
                pairs, total = [(0, 1.0)], 1.0
            pairs = [(joint, weight / total) for joint, weight in pairs]
            pairs += [(0, 0.0)] * (4 - len(pairs))
            joints += struct.pack("<4H", *(joint for joint, _ in pairs))
            weights += struct.pack("<4f", *(weight for _, weight in pairs))
        attributes["JOINTS_0"] = builder.add_accessor(bytes(joints), 5123, len(order), "VEC4", 34962)
        attributes["WEIGHTS_0"] = builder.add_accessor(bytes(weights), 5126, len(order), "VEC4", 34962)

        targets = []
        for lookup in morph_lookup:
            sparse_indices = []
            sparse_values = []
            for local, vertex in enumerate(order):
                delta = lookup.get(vertex)
                if delta is not None:
                    sparse_indices.append(local)
                    sparse_values.append(to_gltf_vector(delta))
            targets.append({"POSITION": builder.add_sparse_vec3(len(order), sparse_indices, sparse_values)})

        role = infer_role(material.name)
        texture_entry = texture_uris.get(material.texture_index)
        is_blend = material.diffuse[3] < 0.99 or any(key in material.name for key in BLEND_NAME_KEYWORDS)
        has_alpha = texture_entry is not None and png_has_alpha(texture_entry[1])

        gltf_name = f"pmx_mat_{material_index:02d}_{role}"
        gltf_material = {
            "name": gltf_name,
            "pbrMetallicRoughness": {
                "baseColorFactor": [material.diffuse[0], material.diffuse[1], material.diffuse[2], material.diffuse[3]],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.75,
            },
            "doubleSided": material.double_sided,
        }
        if is_blend:
            gltf_material["alphaMode"] = "BLEND"
        elif has_alpha:
            gltf_material["alphaMode"] = "MASK"
            gltf_material["alphaCutoff"] = 0.5
        if texture_entry is not None:
            if material.texture_index not in image_index_of:
                gltf_images.append({"uri": texture_entry[0]})
                gltf_textures.append({"source": len(gltf_images) - 1, "sampler": 0})
                image_index_of[material.texture_index] = len(gltf_textures) - 1
            gltf_material["pbrMetallicRoughness"]["baseColorTexture"] = {
                "index": image_index_of[material.texture_index]
            }
        gltf_materials.append(gltf_material)

        rule = {"match": gltf_name, "role": role}
        outline_enabled = material.has_edge and role not in ("Eye", "Brow") and not is_blend
        rule["outline"] = outline_enabled
        if outline_enabled:
            rule["toon_params"] = [round(max(0.2, min(2.0, material.edge_size * 1.6)), 3), 1.0, 1.0, 1.0]
            edge = material.edge_color
            if max(edge[0], edge[1], edge[2]) > 0.02:
                rule["outline_color"] = [edge[0], edge[1], edge[2], 1.0]
        if role == "Eye" and material.name in PARALLAX_EXACT_NAMES:
            rule["eye_parallax"] = True
        sidecar_rules.append(rule)

        primitive = {
            "attributes": attributes,
            "indices": builder.add_accessor(
                struct.pack(f"<{len(local_indices)}I", *local_indices), 5125, len(local_indices), "SCALAR", 34963
            ),
            "material": len(gltf_materials) - 1,
        }
        if targets:
            primitive["targets"] = targets
        primitives.append(primitive)
        report.append(
            (
                material_index,
                material.name,
                gltf_name,
                len(order),
                len(local_indices) // 3,
                gltf_material.get("alphaMode", "OPAQUE"),
                outline_enabled,
            )
        )

    mesh = {"name": name, "primitives": primitives}
    if vertex_morphs:
        mesh["weights"] = [0.0] * len(vertex_morphs)
        mesh["extras"] = {"targetNames": [morph.name for morph in vertex_morphs]}

    mesh_node = len(nodes)
    nodes.append({"name": name + "_mesh", "mesh": 0, "skin": 0})

    gltf = {
        "asset": {"version": "2.0", "generator": "PlanaEngine scripts/convert_pmx_to_gltf.py"},
        "scene": 0,
        "scenes": [{"name": name, "nodes": [0, mesh_node]}],
        "nodes": nodes,
        "meshes": [mesh],
        "skins": [
            {
                "name": name + "_skin",
                "skeleton": 0,
                "joints": list(range(joint_count)),
                "inverseBindMatrices": inverse_bind_accessor,
            }
        ],
        "materials": gltf_materials,
        "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
        "buffers": [{"uri": name + ".bin", "byteLength": len(builder.data)}],
        "bufferViews": builder.views,
        "accessors": builder.accessors,
    }
    if gltf_textures:
        gltf["textures"] = gltf_textures
        gltf["images"] = gltf_images

    spring_extension = build_spring_extension(model, node_of_bone, joint_names, rigid_locked_joints)
    if link_strands and spring_extension:
        link_side_strands(model, node_of_bone, spring_extension, link_strands)
    if spring_extension is not None:
        gltf["extensionsUsed"] = ["VRMC_springBone"]
        gltf["extensions"] = {"VRMC_springBone": spring_extension}

    mmd_rig = build_mmd_rig(model, node_of_bone, target_of_morph)
    gltf["extras"] = {"mmd": mmd_rig}

    with open(os.path.join(output_directory, name + ".bin"), "wb") as handle:
        handle.write(bytes(builder.data))
    with open(os.path.join(output_directory, name + ".gltf"), "w", encoding="utf-8", newline="\n") as handle:
        json.dump(gltf, handle, ensure_ascii=False)
    with open(os.path.join(output_directory, name + ".cook.json"), "w", encoding="utf-8", newline="\n") as handle:
        json.dump(
            {"outline_normals": True, "materials": sidecar_rules, "mmd": summarize_mmd_rig(mmd_rig)},
            handle,
            indent=2,
            ensure_ascii=False,
        )
        handle.write("\n")

    mapped = sorted(joint for joint in joint_names if joint in set(HUMANOID_BONE_NAMES.values()))
    print(
        f"[convert_pmx_to_gltf] {model.name}: {len(model.vertices)} verts, {len(model.bones)} bones "
        f"({len(mapped)} humanoid), {len(vertex_morphs)} vertex morphs, {len(primitives)} primitives"
    )
    if spring_extension is not None:
        print(
            f"  springs: {len(spring_extension['springs'])} chains, "
            f"{sum(len(s['joints']) for s in spring_extension['springs'])} joints, "
            f"{len(spring_extension['colliders'])} colliders"
        )
    print("  mmd rig: " + ", ".join(f"{key} {count}" for key, count in summarize_mmd_rig(mmd_rig).items()))
    for row in report:
        index, material, gltf_name, vertices, triangles, alpha, outline = row
        print(
            f"  mat {index:2d} {material!s:<8} -> {gltf_name!s:<24} verts={vertices:5d} tris={triangles:5d} "
            f"alpha={alpha!s:<6} outline={outline}"
        )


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
