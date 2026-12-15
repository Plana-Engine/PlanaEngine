#!/usr/bin/env python3
"""Builds the standard humanoid animation skeleton GLB (`content/models/mpfb2_human/mpfb2_human.glb`) from
official CC0 MPFB2 (MakeHuman for Blender) data. The GLB holds a skeleton, a skin and animation clips, and no
meshes: the mannequin you see is `ual_mannequin`, which plays these clips through humanoid retargeting.
  - Joint positions: mpfb2/src/mpfb/data/3dobjs/base.obj joint cubes (CC0 1.0 Universal), shaped by the
                     macro targets universal-male-young-averagemuscle-averageweight + asian/caucasian blend
  - Skeleton rig:    mpfb2/src/mpfb/data/rigs/standard/rig.game_engine.json (53 bones: Root, pelvis,
                     spine_01..03, neck_01, head, clavicle_l/r, upperarm_l/r, lowerarm_l/r, hand_l/r,
                     thigh_l/r, calf_l/r, foot_l/r, ball_l/r, thumb_01_l..pinky_03_r)
  - Animations:      every clip in clips/*.json.gz (motion capture and authored clips, see
                     scripts/retarget_humanoid_clips.py) plus 5 procedural clips (WaveUpperBody,
                     HitAdditive, RollRootMotion, GetUpFront, GetUpBack)
"""

import gzip
import json
import math
import pathlib
import struct
import urllib.request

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
    lines = ["", "Animation clips from motion capture (retargeted by scripts/retarget_humanoid_clips.py):"]
    for name, clip in data_clips.items():
        lines.append(f"- {name}: {clip['source']} ({clip['license']})")
    if any(clip["license"] == "Apache-2.0 OR MIT" for clip in data_clips.values()):
        lines += [
            "",
            "The O3DE clips come from https://github.com/o3de/o3de/tree/development/Gems/MotionMatching/Assets/Animations",
            "under Apache-2.0 OR MIT, at your choice: see LICENSE.O3DE-Apache-2.0.txt and LICENSE.O3DE-MIT.txt.",
        ]
    if any("mocap.cs.cmu.edu" in clip["source"] for clip in data_clips.values()):
        lines += [
            "",
            "The CMU clips: the data used in this project was obtained from mocap.cs.cmu.edu.",
            "The database was created with funding from NSF EIA-0196217.",
        ]
    return "\n".join(lines) + "\n"


def main() -> None:
    repo_root = pathlib.Path(__file__).resolve().parent.parent
    # Downloaded CC0 MPFB2 source data, kept beside the GLB it produces (gitignored, re-fetched on demand).
    cache_directory = repo_root / "content" / "models" / "mpfb2_human" / "source"
    output_directory = repo_root / "content" / "models" / "mpfb2_human"
    output_directory.mkdir(parents=True, exist_ok=True)
    ensure_raw_files(cache_directory)

    # 1. Parse base.obj (positions in decimeters, and the vertices of each named group: the joint cubes)
    raw_vertices: list[list[float]] = []
    group_vertex_sets: dict[str, set[int]] = {}
    current_group = "default"

    with open(cache_directory / "base.obj", encoding="utf-8") as f:
        for line in f:
            if line.startswith("v "):
                p = line.split()
                raw_vertices.append([float(p[1]), float(p[2]), float(p[3])])
            elif line.startswith("g "):
                current_group = line.split()[1].strip()
                group_vertex_sets.setdefault(current_group, set())
            elif line.startswith("f "):
                for t in line.split()[1:]:
                    group_vertex_sets.setdefault(current_group, set()).add(int(t.split("/")[0]) - 1)

    # 2. Bake MPFB2 adult young male macro targets onto raw_vertices (still in decimeters)
    macro_recipes = [
        ("male_avg.target.gz", 0.85),
        ("cauc_male.target.gz", 0.50),
        ("asian_male.target.gz", 0.50),
    ]
    for target_file, weight in macro_recipes:
        deltas = load_target_gz(cache_directory / target_file, weight)
        for vi, (dx, dy, dz) in deltas.items():
            if 0 <= vi < len(raw_vertices):
                raw_vertices[vi][0] += dx
                raw_vertices[vi][1] += dy
                raw_vertices[vi][2] += dz

    # Convert decimeters -> meters (+Y Up, +Z Forward) and ground soles at Y = 0.0!
    body_min_y_dm = min(v[1] for v in raw_vertices[:13380])
    tights_min_y_dm = min(raw_vertices[vi][1] for vi in group_vertex_sets["helper-tights"])
    floor_y_dm = min(body_min_y_dm, tights_min_y_dm)

    vertices_m = [[v[0] * 0.1, (v[1] - floor_y_dm) * 0.1, v[2] * 0.1] for v in raw_vertices]

    # 3. Build 53-bone MPFB2 Game-Engine skeleton from rig.game_engine.json & joint-* cubes
    rig_json = json.loads((cache_directory / "rig.game_engine.json").read_text(encoding="utf-8"))

    def resolve_endpoint(endpoint: dict) -> list[float]:
        strat = endpoint.get("strategy", "")
        if strat == "CUBE":
            cname = endpoint["cube_name"]
            if cname == "joint-ground":
                return [0.0, 0.0, 0.0]
            cverts = group_vertex_sets.get(cname)
            if cverts:
                remaining = 1.0 / len(cverts)
                return [
                    sum(vertices_m[i][0] for i in cverts) * remaining,
                    sum(vertices_m[i][1] for i in cverts) * remaining,
                    sum(vertices_m[i][2] for i in cverts) * remaining,
                ]
        elif strat in ("MEAN", "VERTEX"):
            vidxs = endpoint.get("vertex_indices", [])
            if isinstance(vidxs, int):
                vidxs = [vidxs]
            if vidxs:
                remaining = 1.0 / len(vidxs)
                return [
                    sum(vertices_m[i][0] for i in vidxs) * remaining,
                    sum(vertices_m[i][1] for i in vidxs) * remaining,
                    sum(vertices_m[i][2] for i in vidxs) * remaining,
                ]
        dp = endpoint.get("default_position", [0.0, 0.0, 0.0])
        return [dp[0], dp[2] - floor_y_dm * 0.1, -dp[1]]

    ordered_bones: list[str] = []
    remaining = set(rig_json.keys())
    while remaining:
        progressed = False
        for bname in sorted(remaining):
            parent = rig_json[bname].get("parent", "")
            if not parent or parent in ordered_bones:
                ordered_bones.append(bname)
                remaining.remove(bname)
                progressed = True
                break
        if not progressed:
            break

    bone_index_map = {name: index for index, name in enumerate(ordered_bones)}
    bone_parent_index: list[int] = []
    bone_world_position: list[list[float]] = []
    bone_world_rotation: list[list[float]] = []

    for bname in ordered_bones:
        bdesc = rig_json[bname]
        pname = bdesc.get("parent", "")
        bone_parent_index.append(bone_index_map[pname] if pname and pname in bone_index_map else -1)
        head_p = resolve_endpoint(bdesc["head"])
        tail_p = resolve_endpoint(bdesc["tail"])
        if bname == "Root":
            head_p = [0.0, 0.0, 0.0]
            rotation_q = [0.0, 0.0, 0.0, 1.0]
        else:
            y_axis = v_normalize(v_sub(tail_p, head_p))
            hint = [0.0, 0.0, 1.0] if abs(y_axis[2]) < 0.92 else [1.0, 0.0, 0.0]
            x_axis = v_normalize(v_cross(y_axis, hint))
            z_axis = v_normalize(v_cross(x_axis, y_axis))
            rotation_q = mat3_to_quat_xyzw(x_axis, y_axis, z_axis)
        bone_world_position.append(head_p)
        bone_world_rotation.append(rotation_q)

    # Local bind transforms for all 53 joints
    bone_bind_local_t: list[list[float]] = []
    bone_bind_local_r: list[list[float]] = []
    for bidx in range(len(ordered_bones)):
        pidx = bone_parent_index[bidx]
        if pidx >= 0:
            inverse_pq = quat_conj(bone_world_rotation[pidx])
            lt = quat_rotate_vector(inverse_pq, v_sub(bone_world_position[bidx], bone_world_position[pidx]))
            lr = quat_normalize(quat_multiply(inverse_pq, bone_world_rotation[bidx]))
        else:
            lt = list(bone_world_position[bidx])
            lr = list(bone_world_rotation[bidx])
        bone_bind_local_t.append(lt)
        bone_bind_local_r.append(lr)

    pelvis_index = bone_index_map.get("pelvis", 0)

    # 4. Serialize binary GLB
    bin_blob = bytearray()
    buffer_views: list[dict] = []
    accessors: list[dict] = []

    def push_bytes(raw: bytes, target: int | None = None) -> int:
        while len(bin_blob) % 4 != 0:
            bin_blob.append(0)
        offset = len(bin_blob)
        bin_blob.extend(raw)
        bv: dict = {"buffer": 0, "byteOffset": offset, "byteLength": len(raw)}
        if target is not None:
            bv["target"] = target
        buffer_view_index = len(buffer_views)
        buffer_views.append(bv)
        return buffer_view_index

    def push_accessor(
        buffer_view_index: int, component_type: int, count: int, accessor_type: str, vmin=None, vmax=None
    ) -> int:
        accessor: dict = {
            "bufferView": buffer_view_index,
            "componentType": component_type,
            "count": count,
            "type": accessor_type,
        }
        if vmin is not None:
            accessor["min"] = vmin
        if vmax is not None:
            accessor["max"] = vmax
        index = len(accessors)
        accessors.append(accessor)
        return index

    inverse_bind_matrix_floats: list[float] = []
    for bidx in range(len(ordered_bones)):
        inverse_bind_matrix_floats.extend(mat4_inverse_trs(bone_world_position[bidx], bone_world_rotation[bidx]))
    inverse_bind_matrix_view = push_bytes(
        struct.pack(f"<{len(inverse_bind_matrix_floats)}f", *inverse_bind_matrix_floats)
    )
    inverse_bind_matrix_accessor = push_accessor(inverse_bind_matrix_view, 5126, len(ordered_bones), "MAT4")

    children_map: dict[int, list[int]] = {i: [] for i in range(len(ordered_bones))}
    for bidx in range(len(ordered_bones)):
        pidx = bone_parent_index[bidx]
        if pidx >= 0:
            children_map[pidx].append(bidx)

    nodes: list[dict] = []
    for bidx, bname in enumerate(ordered_bones):
        node_object: dict = {
            "name": bname,
            "translation": bone_bind_local_t[bidx],
            "rotation": bone_bind_local_r[bidx],
        }
        if children_map[bidx]:
            node_object["children"] = children_map[bidx]
        nodes.append(node_object)

    # 5. Calibrate T-pose model rotations (matching HumanoidAutoMapper.cpp) & bake the humanoid clips
    bone_tpose_rotation = [list(q) for q in bone_world_rotation]
    cos_4deg = math.cos(math.radians(4.0))

    def calibrate_segment(
        parent_name: str, child_name: str, ideal_direction: list[float], accumulated_swing: list[float]
    ) -> list[float]:
        p_i = bone_index_map[parent_name]
        c_i = bone_index_map[child_name]
        raw_segment = v_sub(bone_world_position[c_i], bone_world_position[p_i])
        segment_length = v_length(raw_segment)
        if segment_length <= 1e-4:
            bone_tpose_rotation[p_i] = quat_normalize(quat_multiply(accumulated_swing, bone_world_rotation[p_i]))
            return accumulated_swing
        rotated_direction = v_normalize(
            quat_rotate_vector(
                accumulated_swing,
                [raw_segment[0] / segment_length, raw_segment[1] / segment_length, raw_segment[2] / segment_length],
            )
        )
        cos_angle = max(-1.0, min(1.0, v_dot(rotated_direction, ideal_direction)))
        total_swing = accumulated_swing
        if cos_angle < cos_4deg:
            extra = shortest_arc_quat(rotated_direction, ideal_direction)
            total_swing = quat_normalize(quat_multiply(extra, accumulated_swing))
        bone_tpose_rotation[p_i] = quat_normalize(quat_multiply(total_swing, bone_world_rotation[p_i]))
        return total_swing

    ident_q = [0.0, 0.0, 0.0, 1.0]
    lu_s = calibrate_segment("upperarm_l", "lowerarm_l", [1.0, 0.0, 0.0], ident_q)
    ll_s = calibrate_segment("lowerarm_l", "hand_l", [1.0, 0.0, 0.0], lu_s)
    bone_tpose_rotation[bone_index_map["hand_l"]] = quat_normalize(
        quat_multiply(ll_s, bone_world_rotation[bone_index_map["hand_l"]])
    )

    ru_s = calibrate_segment("upperarm_r", "lowerarm_r", [-1.0, 0.0, 0.0], ident_q)
    rl_s = calibrate_segment("lowerarm_r", "hand_r", [-1.0, 0.0, 0.0], ru_s)
    bone_tpose_rotation[bone_index_map["hand_r"]] = quat_normalize(
        quat_multiply(rl_s, bone_world_rotation[bone_index_map["hand_r"]])
    )

    lt_s = calibrate_segment("thigh_l", "calf_l", [0.0, -1.0, 0.0], ident_q)
    calibrate_segment("calf_l", "foot_l", [0.0, -1.0, 0.0], lt_s)

    rt_s = calibrate_segment("thigh_r", "calf_r", [0.0, -1.0, 0.0], ident_q)
    calibrate_segment("calf_r", "foot_r", [0.0, -1.0, 0.0], rt_s)

    vrm_to_mpfb = {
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
    mpfb_to_vrm = {mpfb: vrm for vrm, mpfb in vrm_to_mpfb.items()}
    mapped_bone_indices = {bone_index_map[m] for m in vrm_to_mpfb.values() if m in bone_index_map}
    pelvis_bind_position = bone_world_position[pelvis_index]
    hips_scale = pelvis_bind_position[1] / 0.94

    def relaxed_finger_rotations() -> dict[int, list[float]]:
        """Local rotations of a loosely curled hand: the bind pose spreads the fingers, and no clip moves them."""
        curl_deg = {"index": (18, 24, 16), "middle": (24, 28, 18), "ring": (28, 30, 20), "pinky": (30, 32, 20)}
        rotations: dict[int, list[float]] = {}

        def curl(bone: str, axis: list[float], angle_deg: float) -> None:
            bidx = bone_index_map[bone]
            half = 0.5 * math.radians(angle_deg)
            turn = [*(math.sin(half) * c for c in v_normalize(axis)), math.cos(half)]
            parent_r = bone_world_rotation[bone_parent_index[bidx]]
            rotations[bidx] = quat_normalize(
                quat_multiply(quat_conj(parent_r), quat_multiply(turn, bone_world_rotation[bidx]))
            )

        for side in ("l", "r"):
            joints = {
                f"{finger}_{i}": bone_world_position[bone_index_map[f"{finger}_0{i}_{side}"]]
                for finger in ("thumb", "index", "middle", "ring", "pinky")
                for i in (1, 2, 3)
            }
            # The bind pose already bends each finger a little towards the palm; keep bending about that axis.
            bend = [0.0, 0.0, 0.0]
            for finger in ("index", "middle", "ring"):
                first = v_sub(joints[f"{finger}_2"], joints[f"{finger}_1"])
                bend = v_add(bend, v_normalize(v_cross(first, v_sub(joints[f"{finger}_3"], joints[f"{finger}_2"]))))
            for finger, angles in curl_deg.items():
                for i, angle_deg in enumerate(angles, start=1):
                    curl(f"{finger}_0{i}_{side}", bend, angle_deg)
            # The thumb closes towards the index finger instead of pointing away from the hand.
            thumb = v_sub(joints["thumb_3"], joints["thumb_1"])
            closing = v_cross(thumb, v_sub(joints["index_3"], joints["thumb_1"]))
            for i, angle_deg in ((1, 22), (2, 10), (3, 8)):
                curl(f"thumb_0{i}_{side}", closing, angle_deg)
        return rotations

    finger_rotations = relaxed_finger_rotations()

    def make_clip(name: str, duration: float, num_samples: int, pose_function) -> dict:
        times = [duration * i / (num_samples - 1) for i in range(num_samples)]
        t_bv = push_bytes(struct.pack(f"<{len(times)}f", *times))
        time_accessor = push_accessor(t_bv, 5126, len(times), "SCALAR", [times[0]], [times[-1]])

        pelvis_translation_samples: list[list[float]] = []
        joint_rotation_samples: list[list[list[float]]] = [[] for _ in range(len(ordered_bones))]

        for sample_index, t in enumerate(times):
            ph = sample_index / (num_samples - 1)
            hips_position, rotation_dict = pose_function(t, ph)

            scaled_delta = [
                hips_position[0] * hips_scale,
                (hips_position[1] - 0.94) * hips_scale,
                hips_position[2] * hips_scale,
            ]
            pelvis_translation_samples.append(
                [
                    pelvis_bind_position[0] + scaled_delta[0],
                    pelvis_bind_position[1] + scaled_delta[1],
                    pelvis_bind_position[2] + scaled_delta[2],
                ]
            )

            # 1) Accumulate T-pose model-space rotation deltas down the humanoid hierarchy
            delta_model = [ident_q for _ in range(len(ordered_bones))]
            target_model_rotation = [ident_q for _ in range(len(ordered_bones))]

            for bidx, bname in enumerate(ordered_bones):
                pidx = bone_parent_index[bidx]
                parent_delta = delta_model[pidx] if pidx >= 0 else ident_q
                vrm_name = mpfb_to_vrm.get(bname)
                local_delta = rotation_dict.get(vrm_name, ident_q) if vrm_name else ident_q
                current_delta = quat_normalize(quat_multiply(parent_delta, local_delta))
                delta_model[bidx] = current_delta

                parent_model_r = target_model_rotation[pidx] if pidx >= 0 else ident_q
                if bidx in mapped_bone_indices:
                    animation_model_r = quat_normalize(quat_multiply(current_delta, bone_tpose_rotation[bidx]))
                    local_r = quat_normalize(quat_multiply(quat_conj(parent_model_r), animation_model_r))
                    target_model_rotation[bidx] = animation_model_r
                else:
                    local_r = bone_bind_local_r[bidx]
                    target_model_rotation[bidx] = quat_normalize(quat_multiply(parent_model_r, local_r))
                joint_rotation_samples[bidx].append(local_r)

        samplers: list[dict] = []
        channels: list[dict] = []

        # Emit pelvis translation channel
        pelvis_translation_flat = [c for v in pelvis_translation_samples for c in v]
        pelvis_translation_accessor = push_accessor(
            push_bytes(struct.pack(f"<{len(pelvis_translation_flat)}f", *pelvis_translation_flat)),
            5126,
            len(times),
            "VEC3",
        )
        s_i = len(samplers)
        samplers.append({"input": time_accessor, "output": pelvis_translation_accessor, "interpolation": "LINEAR"})
        channels.append({"sampler": s_i, "target": {"node": pelvis_index, "path": "translation"}})

        # Emit rotation channels for joints that deviate from bind pose
        for bidx in range(len(ordered_bones)):
            bind_q = bone_bind_local_r[bidx]
            deviates = any(
                abs(q[0] * bind_q[0] + q[1] * bind_q[1] + q[2] * bind_q[2] + q[3] * bind_q[3]) < 0.999995
                for q in joint_rotation_samples[bidx]
            )
            if not deviates:
                continue
            rotation_flat = [c for q in joint_rotation_samples[bidx] for c in q]
            rotation_accessor = push_accessor(
                push_bytes(struct.pack(f"<{len(rotation_flat)}f", *rotation_flat)), 5126, len(times), "VEC4"
            )
            s_i = len(samplers)
            samplers.append({"input": time_accessor, "output": rotation_accessor, "interpolation": "LINEAR"})
            channels.append({"sampler": s_i, "target": {"node": bidx, "path": "rotation"}})

        # The relaxed hand never moves, so two keys per finger joint are enough.
        hold_times = [0.0, duration]
        hold_accessor = push_accessor(push_bytes(struct.pack("<2f", *hold_times)), 5126, 2, "SCALAR", [0.0], [duration])
        for bidx, rotation in finger_rotations.items():
            hold_bv = push_bytes(struct.pack("<8f", *rotation, *rotation))
            samplers.append(
                {"input": hold_accessor, "output": push_accessor(hold_bv, 5126, 2, "VEC4"), "interpolation": "LINEAR"}
            )
            channels.append({"sampler": len(samplers) - 1, "target": {"node": bidx, "path": "rotation"}})

        return {"name": name, "samplers": samplers, "channels": channels}

    def relaxed_arms(left_forward: float = 0.0, right_forward: float = 0.0, elbow: float = 0.25) -> dict:
        return {
            "leftUpperArm": quat_euler_xyz(left_forward, 0.0, -1.22),
            "rightUpperArm": quat_euler_xyz(right_forward, 0.0, 1.22),
            "leftLowerArm": quat_euler_xyz(-elbow, 0.25, 0.0),
            "rightLowerArm": quat_euler_xyz(-elbow, -0.25, 0.0),
        }

    def pose_wave_upper(t: float, ph: float):
        w = math.sin(ph * 4.0 * math.pi)
        rots = {
            "spine": quat_euler_xyz(0.0, 0.05, 0.04),
            "chest": quat_euler_xyz(0.0, 0.06, 0.04),
            "leftUpperArm": quat_euler_xyz(0.0, 0.0, -1.22),
            "leftLowerArm": quat_euler_xyz(-0.25, 0.2, 0.0),
            "rightUpperArm": quat_euler_xyz(-0.18, 0.0, -0.45),
            "rightLowerArm": quat_euler_xyz(-0.20, 0.0, -1.15 + 0.34 * w),
            "head": quat_euler_xyz(0.0, -0.08, 0.06 * w),
        }
        return [0.0, 0.94, 0.0], rots

    def pose_hit_additive(t: float, ph: float):
        recoil = math.sin(ph * math.pi)
        rots = {
            "spine": quat_euler_xyz(-0.22 * recoil, 0.14 * recoil, 0.0),
            "chest": quat_euler_xyz(-0.26 * recoil, 0.18 * recoil, 0.0),
            "head": quat_euler_xyz(-0.30 * recoil, -0.12 * recoil, 0.0),
        }
        return [0.0, 0.94, 0.0], rots

    def pose_roll_root_motion(t: float, ph: float):
        z_travel = 2.4 * (ph * ph * (3.0 - 2.0 * ph))
        tuck = math.sin(ph * math.pi)
        rots = relaxed_arms(-0.7 * tuck, -0.7 * tuck, 0.9 * tuck + 0.2)
        rots["hips"] = quat_euler_xyz(ph * 2.0 * math.pi, 0.0, 0.0)
        rots["spine"] = quat_euler_xyz(0.65 * tuck, 0.0, 0.0)
        rots["chest"] = quat_euler_xyz(0.55 * tuck, 0.0, 0.0)
        rots["leftUpperLeg"] = quat_euler_xyz(-1.1 * tuck, 0.0, 0.0)
        rots["rightUpperLeg"] = quat_euler_xyz(-1.1 * tuck, 0.0, 0.0)
        rots["leftLowerLeg"] = quat_euler_xyz(1.5 * tuck, 0.0, 0.0)
        rots["rightLowerLeg"] = quat_euler_xyz(1.5 * tuck, 0.0, 0.0)
        return [0.0, 0.94 - 0.48 * tuck, z_travel], rots

    def pose_get_up_front(t: float, ph: float):
        remaining = 1.0 - (ph * ph * (3.0 - 2.0 * ph))
        rots = relaxed_arms(-0.9 * remaining, -0.9 * remaining, 1.1 * remaining + 0.2)
        rots["hips"] = quat_euler_xyz(1.45 * remaining, 0.0, 0.0)
        rots["spine"] = quat_euler_xyz(0.35 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["leftUpperLeg"] = quat_euler_xyz(-0.8 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["rightUpperLeg"] = quat_euler_xyz(-0.5 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["leftLowerLeg"] = quat_euler_xyz(1.1 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["rightLowerLeg"] = quat_euler_xyz(0.8 * math.sin(ph * math.pi), 0.0, 0.0)
        return [0.0, 0.18 * remaining + 0.94 * (1.0 - remaining), 0.0], rots

    def pose_get_up_back(t: float, ph: float):
        remaining = 1.0 - (ph * ph * (3.0 - 2.0 * ph))
        rots = relaxed_arms(0.6 * remaining, 0.6 * remaining, 0.9 * remaining + 0.2)
        rots["hips"] = quat_euler_xyz(-1.45 * remaining, 0.0, 0.0)
        rots["spine"] = quat_euler_xyz(0.55 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["leftUpperLeg"] = quat_euler_xyz(-0.9 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["rightUpperLeg"] = quat_euler_xyz(-0.9 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["leftLowerLeg"] = quat_euler_xyz(1.3 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["rightLowerLeg"] = quat_euler_xyz(1.3 * math.sin(ph * math.pi), 0.0, 0.0)
        return [0.0, 0.18 * remaining + 0.94 * (1.0 - remaining), 0.0], rots

    # Clips retargeted or authored into clips/ (scripts/retarget_humanoid_clips.py, author_*_clips.py).
    clips_directory = output_directory / "clips"
    data_clips = {}
    for path in sorted(clips_directory.glob("*.json.gz")):
        data_clips[path.name.removesuffix(".json.gz")] = json.loads(gzip.decompress(path.read_bytes()))

    def data_pose_function(clip: dict):
        frames = clip["frames"]
        last = len(frames) - 1

        def _pose(t: float, ph: float):
            position = ph * last
            lower = min(last, int(math.floor(position)))
            upper = min(last, lower + 1)
            alpha = position - lower
            a, b = frames[lower], frames[upper]
            hips = [a["hips"][k] + (b["hips"][k] - a["hips"][k]) * alpha for k in range(3)]
            rots = {}
            for bone, qa in a["rotations"].items():
                qb = b["rotations"][bone]
                sign = -1.0 if sum(qa[k] * qb[k] for k in range(4)) < 0.0 else 1.0
                rots[bone] = quat_normalize([qa[k] + (sign * qb[k] - qa[k]) * alpha for k in range(4)])
            return hips, rots

        return _pose

    procedural = [
        ("WaveUpperBody", 1.20, 17, pose_wave_upper),
        ("HitAdditive", 0.40, 9, pose_hit_additive),
        ("RollRootMotion", 0.80, 17, pose_roll_root_motion),
        ("GetUpFront", 0.70, 15, pose_get_up_front),
        ("GetUpBack", 0.70, 15, pose_get_up_back),
    ]
    animations = [make_clip(*entry) for entry in procedural]
    for name, clip in data_clips.items():
        if name in {entry[0] for entry in procedural}:
            raise SystemExit(f"[mpfb2] clips/{name}.json.gz has the name of a procedural clip")
        frame_count = len(clip["frames"])
        animations.append(make_clip(name, (frame_count - 1) / clip["fps"], frame_count, data_pose_function(clip)))

    gltf_root = {
        "asset": {
            "version": "2.0",
            "generator": "PlanaEngine MPFB2 Official CC0 Builder",
            "copyright": "CC0 1.0 Universal (MakeHuman / MPFB2 Community)",
        },
        "scene": 0,
        "scenes": [{"name": "Mpfb2HumanSkeleton", "nodes": [0]}],
        "nodes": nodes,
        "skins": [
            {
                "name": "MpfbGameEngineRig",
                "skeleton": 0,
                "joints": list(range(len(ordered_bones))),
                "inverseBindMatrices": inverse_bind_matrix_accessor,
            }
        ],
        "animations": animations,
        "buffers": [{"byteLength": len(bin_blob)}],
        "bufferViews": buffer_views,
        "accessors": accessors,
    }

    json_bytes = json.dumps(gltf_root, separators=(",", ":")).encode("utf-8")
    while len(json_bytes) % 4 != 0:
        json_bytes += b" "
    while len(bin_blob) % 4 != 0:
        bin_blob.append(0)

    total_length = 12 + 8 + len(json_bytes) + 8 + len(bin_blob)
    out_glb = output_directory / "mpfb2_human.glb"
    with open(out_glb, "wb") as f:
        f.write(struct.pack("<III", 0x46546C67, 2, total_length))
        f.write(struct.pack("<II", len(json_bytes), 0x4E4F534A))
        f.write(json_bytes)
        f.write(struct.pack("<II", len(bin_blob), 0x004E4942))
        f.write(bin_blob)

    (output_directory / "LICENSE.txt").write_text(
        "mpfb2_human.glb\n"
        "License: CC0 1.0 Universal (Public Domain)\n"
        "Source: MakeHuman / MPFB2 (https://github.com/makehumancommunity/mpfb2)\n"
        "Rig: MPFB2 Game-Engine 53-bone humanoid skeleton (no meshes) + animation clips.\n"
        + clip_attributions(data_clips),
        encoding="utf-8",
    )
    print(
        f"[mpfb2] Wrote {out_glb} ({out_glb.stat().st_size / 1024:.1f} KB, "
        f"{len(ordered_bones)} bones, {len(animations)} clips)"
    )


if __name__ == "__main__":
    main()
