#!/usr/bin/env python3
"""Converts a MikuMikuDance .pmx model into an engine-ready glTF 2.0 + `.cook.json` sidecar.

LOCAL-ONLY TOOL: most MMD models forbid redistribution. Point --output at an
ignored path (`content/local/models/<asset>/converted/`) and never commit the results.

What it produces:
  <name>.gltf / <name>.bin   skinned mesh (one primitive per PMX material), vertex morph targets
                             (sparse), COLOR_0 alpha = PMX per-vertex edge scale (outline width),
                             humanoid joints renamed to VRM-style names for HumanoidAutoMapper,
                             and a `VRMC_springBone` extension built from hair / skirt bone chains
  tex_<n>.<ext>              textures copied under ASCII names
  <name>.cook.json           Toon shading + part roles + outline options per material

Conventions: PMX is left-handed (+Y up, model faces -Z, ~0.08 m per unit). Output is glTF
right-handed, +Z forward, meters (Z negated, triangle winding flipped).

Usage:
  python scripts/convert_pmx_to_gltf.py --input <model.pmx> --output <dir> --name <ascii_name>
"""

import argparse
import json
import os
import shutil
import struct
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pmx_reader import read_pmx  # noqa: E402

MMD_UNIT_TO_METERS = 0.08

# MMD standard bone names -> VRM humanoid names recognized by the cooker's HumanoidAutoMapper.
HUMANOID_BONE_NAMES = {
    "腰": "Hips", "上半身": "Spine", "上半身3": "Chest", "上半身2": "UpperChest",
    "首": "Neck", "頭": "Head", "左目": "LeftEye", "右目": "RightEye",
    "左肩": "LeftShoulder", "左腕": "LeftUpperArm", "左ひじ": "LeftLowerArm", "左手首": "LeftHand",
    "右肩": "RightShoulder", "右腕": "RightUpperArm", "右ひじ": "RightLowerArm", "右手首": "RightHand",
    "左足": "LeftUpperLeg", "左ひざ": "LeftLowerLeg", "左足首": "LeftFoot", "左つま先": "LeftToes",
    "右足": "RightUpperLeg", "右ひざ": "RightLowerLeg", "右足首": "RightFoot", "右つま先": "RightToes",
}
FINGER_NAMES = {
    "親指０": "ThumbMetacarpal", "親指１": "ThumbProximal", "親指２": "ThumbDistal",
    "人指１": "IndexProximal", "人指２": "IndexIntermediate", "人指３": "IndexDistal",
    "中指１": "MiddleProximal", "中指２": "MiddleIntermediate", "中指３": "MiddleDistal",
    "薬指１": "RingProximal", "薬指２": "RingIntermediate", "薬指３": "RingDistal",
    "小指１": "LittleProximal", "小指２": "LittleIntermediate", "小指３": "LittleDistal",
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


def to_gltf_vec(v, scale=MMD_UNIT_TO_METERS):
    return (v[0] * scale, v[1] * scale, -v[2] * scale)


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


def build_spring_extension(model, node_of_bone, joint_names):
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
        return list(to_gltf_vec((b[0] - a[0], b[1] - a[1], b[2] - a[2])))

    add_collider("head", "頭", {"sphere": {"offset": [0.0, 0.075, 0.005], "radius": 0.088}})
    add_collider("head", "首", {"sphere": {"offset": [0.0, 0.0, 0.0], "radius": 0.045}})
    add_collider("head", "上半身2", {"sphere": {"offset": [0.0, 0.04, 0.0], "radius": 0.105}})
    for side in ("左", "右"):
        if side + "足" in name_to_bone and side + "ひざ" in name_to_bone:
            add_collider("legs", side + "足", {"capsule": {
                "offset": [0.0, 0.0, 0.0], "radius": 0.046, "tail": bone_offset(side + "足", side + "ひざ")}})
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
            "joints": [{
                "node": node_of_bone[bone_index],
                "hitRadius": hit_radius,
                "stiffness": stiffness,
                "gravityPower": gravity,
                "gravityDir": [0.0, -1.0, 0.0],
                "dragForce": drag,
            } for bone_index in chain],
        }
        if group in group_names:
            entry["colliderGroups"] = [group_names.index(group)]
        spring_json.append(entry)

    if not spring_json:
        return None
    return {"specVersion": "1.0", "colliders": colliders, "colliderGroups": collider_groups, "springs": spring_json}


def convert(input_path, output_dir, name, skip_materials):
    model = read_pmx(input_path)
    source_dir = os.path.dirname(os.path.abspath(input_path))
    os.makedirs(output_dir, exist_ok=True)

    # ---------------------------------------------------------------- textures (ASCII copies)
    texture_uris = {}
    for index, relative in enumerate(model.textures):
        source = os.path.join(source_dir, relative.replace("\\", os.sep))
        extension = os.path.splitext(source)[1].lower()
        if not os.path.isfile(source) or extension not in (".png", ".jpg", ".jpeg"):
            continue
        uri = f"tex_{index}{extension}"
        shutil.copyfile(source, os.path.join(output_dir, uri))
        texture_uris[index] = (uri, source)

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
        local = to_gltf_vec(tuple(bone.position[i] - parent_position[i] for i in range(3)))
        nodes.append({"name": joint_names[index], "translation": list(local)})
    for index, bone in enumerate(model.bones):
        parent_node = nodes[node_of_bone[bone.parent]] if bone.parent >= 0 else nodes[0]
        parent_node.setdefault("children", []).append(node_of_bone[index])

    builder = BinaryBuilder()
    inverse_bind = bytearray(struct.pack("<16f", 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1))
    for bone in model.bones:
        world = to_gltf_vec(bone.position)
        inverse_bind += struct.pack("<16f", 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -world[0], -world[1], -world[2], 1)
    joint_count = len(model.bones) + 1
    inverse_bind_accessor = builder.add_accessor(bytes(inverse_bind), 5126, joint_count, "MAT4")

    # ---------------------------------------------------------------- materials / primitives
    vertex_morphs = [morph for morph in model.morphs if morph.kind == 1 and morph.vertex_offsets]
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
        source_indices = model.indices[first:first + material.index_count]

        remap = {}
        order = []
        local_indices = []
        for triangle in range(0, len(source_indices) - 2, 3):
            a, b, c = source_indices[triangle:triangle + 3]
            for vertex in (a, c, b):  # flipped winding for the Z-negated right-handed frame
                if vertex not in remap:
                    remap[vertex] = len(order)
                    order.append(vertex)
                local_indices.append(remap[vertex])

        positions = [to_gltf_vec(model.vertices[v].position) for v in order]
        normals = [to_gltf_vec(model.vertices[v].normal, 1.0) for v in order]
        attributes = {
            "POSITION": builder.add_accessor(
                b"".join(struct.pack("<3f", *p) for p in positions), 5126, len(order), "VEC3", 34962,
                {"min": [min(p[i] for p in positions) for i in range(3)],
                 "max": [max(p[i] for p in positions) for i in range(3)]}),
            "NORMAL": builder.add_accessor(
                b"".join(struct.pack("<3f", *n) for n in normals), 5126, len(order), "VEC3", 34962),
            "TEXCOORD_0": builder.add_accessor(
                b"".join(struct.pack("<2f", *model.vertices[v].uv) for v in order), 5126, len(order), "VEC2", 34962),
        }
        # COLOR_0 alpha = PMX per-vertex edge scale -> CharacterOutlinePass width.
        attributes["COLOR_0"] = builder.add_accessor(
            b"".join(struct.pack("<4f", 1.0, 1.0, 1.0, max(0.0, min(1.0, model.vertices[v].edge_scale)))
                     for v in order), 5126, len(order), "VEC4", 34962)

        joints = bytearray()
        weights = bytearray()
        for v in order:
            vertex = model.vertices[v]
            pairs = [(node_of_bone[bone], weight) for bone, weight in zip(vertex.bones, vertex.weights)
                     if bone >= 0 and weight > 0.0]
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
                    sparse_values.append(to_gltf_vec(delta))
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
            gltf_material["pbrMetallicRoughness"]["baseColorTexture"] = {"index": image_index_of[material.texture_index]}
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
                struct.pack(f"<{len(local_indices)}I", *local_indices), 5125, len(local_indices), "SCALAR", 34963),
            "material": len(gltf_materials) - 1,
        }
        if targets:
            primitive["targets"] = targets
        primitives.append(primitive)
        report.append((material_index, material.name, gltf_name, len(order), len(local_indices) // 3,
                       gltf_material.get("alphaMode", "OPAQUE"), outline_enabled))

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
        "skins": [{"name": name + "_skin", "skeleton": 0, "joints": list(range(joint_count)),
                   "inverseBindMatrices": inverse_bind_accessor}],
        "materials": gltf_materials,
        "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
        "buffers": [{"uri": name + ".bin", "byteLength": len(builder.data)}],
        "bufferViews": builder.views,
        "accessors": builder.accessors,
    }
    if gltf_textures:
        gltf["textures"] = gltf_textures
        gltf["images"] = gltf_images

    spring_extension = build_spring_extension(model, node_of_bone, joint_names)
    if spring_extension is not None:
        gltf["extensionsUsed"] = ["VRMC_springBone"]
        gltf["extensions"] = {"VRMC_springBone": spring_extension}

    with open(os.path.join(output_dir, name + ".bin"), "wb") as handle:
        handle.write(bytes(builder.data))
    with open(os.path.join(output_dir, name + ".gltf"), "w", encoding="utf-8", newline="\n") as handle:
        json.dump(gltf, handle, ensure_ascii=False)
    with open(os.path.join(output_dir, name + ".cook.json"), "w", encoding="utf-8", newline="\n") as handle:
        json.dump({"outline_normals": True, "materials": sidecar_rules}, handle, indent=2)
        handle.write("\n")

    mapped = sorted(joint for joint in joint_names if joint in set(HUMANOID_BONE_NAMES.values()))
    print(f"[convert_pmx_to_gltf] {model.name}: {len(model.vertices)} verts, {len(model.bones)} bones "
          f"({len(mapped)} humanoid), {len(vertex_morphs)} vertex morphs, {len(primitives)} primitives")
    if spring_extension is not None:
        print(f"  springs: {len(spring_extension['springs'])} chains, "
              f"{sum(len(s['joints']) for s in spring_extension['springs'])} joints, "
              f"{len(spring_extension['colliders'])} colliders")
    for row in report:
        print("  mat %2d %-8s -> %-24s verts=%5d tris=%5d alpha=%-6s outline=%s" % row)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--input", required=True, help="Source .pmx file")
    parser.add_argument("--output", required=True, help="Output directory (use an ignored content/local/models path)")
    parser.add_argument("--name", required=True, help="ASCII base name for the generated files")
    parser.add_argument("--skip-material", action="append", default=[], help="PMX material name to drop (repeatable)")
    args = parser.parse_args()
    convert(args.input, args.output, args.name, set(args.skip_material))


if __name__ == "__main__":
    main()
