#!/usr/bin/env python3
"""Builds an authentic CC0 MPFB2 (MakeHuman for Blender) 53-bone humanoid GLB
(`content/models/mpfb2_human/mpfb2_human.glb`) directly from official CC0 MPFB2 data:
  - Mesh topology: mpfb2/src/mpfb/data/3dobjs/base.obj (CC0 1.0 Universal)
  - Macro targets: universal-male-young-averagemuscle-averageweight + asian/caucasian blend
  - Skeleton rig:  mpfb2/src/mpfb/data/rigs/standard/rig.game_engine.json (53 bones: Root, pelvis,
                   spine_01..03, neck_01, head, clavicle_l/r, upperarm_l/r, lowerarm_l/r, hand_l/r,
                   thigh_l/r, calf_l/r, foot_l/r, ball_l/r, thumb_01_l..pinky_03_r)
  - Skin weights:  mpfb2/src/mpfb/data/rigs/standard/weights.game_engine.json (CC0)
  - Expressions:   mpfb2/src/mpfb/data/targets/expression/units/caucasian/*.target.gz
                   (eyeBlinkLeft, eyeBlinkRight, Happy, Angry, Sad, jawOpen)
  - Modular parts: 9 skinned glTF meshes (mesh_0..mesh_4 default scene outfit + mesh_5 crimson
                   jacket variant + mesh_6 brushed-steel wristband accessory + mesh_7 standard mannequin:
                   the whole unclothed body and eyes in one plain gray material, mat_9 + mesh_8 capsule
                   mannequin: one rigid capsule per bone, left blue, right orange, front halves lighter)
  - Animations:    13 calibrated humanoid locomotion, layered upper-body, root-motion, & get-up clips
"""

import gzip
import json
import math
import pathlib
import struct
import urllib.request
import zlib

MPFB_RAW_BASE = "https://raw.githubusercontent.com/makehumancommunity/mpfb2/master/src/mpfb/data"

REQUIRED_FILES = {
    "base.obj": f"{MPFB_RAW_BASE}/3dobjs/base.obj",
    "rig.game_engine.json": f"{MPFB_RAW_BASE}/rigs/standard/rig.game_engine.json",
    "weights.game_engine.json": f"{MPFB_RAW_BASE}/rigs/standard/weights.game_engine.json",
    "male_avg.target.gz": (
        f"{MPFB_RAW_BASE}/targets/macrodetails/universal-male-young-averagemuscle-averageweight.target.gz"
    ),
    "cauc_male.target.gz": f"{MPFB_RAW_BASE}/targets/macrodetails/caucasian-male-young.target.gz",
    "asian_male.target.gz": f"{MPFB_RAW_BASE}/targets/macrodetails/asian-male-young.target.gz",
    "blink_l.target.gz": f"{MPFB_RAW_BASE}/targets/expression/units/caucasian/eye-left-closure.target.gz",
    "blink_r.target.gz": f"{MPFB_RAW_BASE}/targets/expression/units/caucasian/eye-right-closure.target.gz",
    "smile.target.gz": f"{MPFB_RAW_BASE}/targets/expression/units/caucasian/mouth-corner-puller.target.gz",
    "mouth_open.target.gz": f"{MPFB_RAW_BASE}/targets/expression/units/caucasian/mouth-open.target.gz",
    "mouth_sad.target.gz": f"{MPFB_RAW_BASE}/targets/expression/units/caucasian/mouth-depression.target.gz",
    "brow_down_l.target.gz": f"{MPFB_RAW_BASE}/targets/expression/units/caucasian/eyebrows-left-down.target.gz",
    "brow_down_r.target.gz": f"{MPFB_RAW_BASE}/targets/expression/units/caucasian/eyebrows-right-down.target.gz",
}


def ensure_raw_files(cache_dir: pathlib.Path) -> None:
    cache_dir.mkdir(parents=True, exist_ok=True)
    for filename, url in REQUIRED_FILES.items():
        dest = cache_dir / filename
        if not dest.exists():
            print(f"[mpfb2] Downloading {filename}...")
            urllib.request.urlretrieve(url, dest)


def make_png_rgba8(width: int, height: int, rgba_bytes: bytes) -> bytes:
    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    raw_rows = bytearray()
    stride = width * 4
    for y in range(height):
        raw_rows.append(0)
        raw_rows.extend(rgba_bytes[y * stride : (y + 1) * stride])

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(raw_rows), 9)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def build_eye_png(size: int = 128) -> bytes:
    buf = bytearray(size * size * 4)
    cx = (size - 1) * 0.5
    cy = (size - 1) * 0.5
    pupil_r = size * 0.145
    iris_r = size * 0.305
    limbus_r = size * 0.335
    for y in range(size):
        for x in range(size):
            dx = x - cx
            dy = y - cy
            dist = math.sqrt(dx * dx + dy * dy)
            if dist < pupil_r:
                r, g, b = 18, 18, 22
            elif dist < iris_r:
                t = (dist - pupil_r) / max(1e-5, iris_r - pupil_r)
                angle = math.atan2(dy, dx)
                striation = 0.90 + 0.10 * math.sin(angle * 22.0)
                r = int(min(255, (92 + 34 * (1.0 - t)) * striation))
                g = int(min(255, (62 + 26 * (1.0 - t)) * striation))
                b = int(min(255, (42 + 16 * (1.0 - t)) * striation))
            elif dist < limbus_r:
                r, g, b = 44, 34, 30
            else:
                vignette = max(0.84, 1.0 - 0.18 * max(0.0, (dist - limbus_r) / (size * 0.5)))
                r = int(244 * vignette)
                g = int(240 * vignette)
                b = int(236 * vignette)
            hx = x - (cx - size * 0.08)
            hy = y - (cy - size * 0.09)
            if hx * hx + hy * hy < (size * 0.042) ** 2:
                r, g, b = 252, 252, 255
            idx = (y * size + x) * 4
            buf[idx : idx + 4] = bytes((r, g, b, 255))
    return make_png_rgba8(size, size, bytes(buf))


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


def v_len(a):
    return math.sqrt(max(0.0, v_dot(a, a)))


def v_norm(a):
    length = v_len(a)
    if length < 1e-9:
        return [0.0, 1.0, 0.0]
    return [a[0] / length, a[1] / length, a[2] / length]


def quat_norm(q):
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
    return quat_norm([qx, qy, qz, qw])


def quat_conj(q):
    return [-q[0], -q[1], -q[2], q[3]]


def quat_mul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return [
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    ]


def quat_axis_angle(axis, angle_rad: float):
    u = v_norm(axis)
    half = 0.5 * angle_rad
    s = math.sin(half)
    c = math.cos(half)
    return [u[0] * s, u[1] * s, u[2] * s, c]


def quat_euler_xyz(rx: float, ry: float, rz: float):
    qx = quat_axis_angle([1.0, 0.0, 0.0], rx)
    qy = quat_axis_angle([0.0, 1.0, 0.0], ry)
    qz = quat_axis_angle([0.0, 0.0, 1.0], rz)
    return quat_mul(quat_mul(qy, qx), qz)


def shortest_arc_quat(from_u, to_u):
    cos_t = max(-1.0, min(1.0, v_dot(from_u, to_u)))
    if cos_t > 0.99995:
        return [0.0, 0.0, 0.0, 1.0]
    if cos_t < -0.99995:
        ortho = v_cross([0.0, 0.0, 1.0], from_u)
        if v_dot(ortho, ortho) < 1e-6:
            ortho = v_cross([0.0, 1.0, 0.0], from_u)
        ortho = v_norm(ortho)
        return [ortho[0], ortho[1], ortho[2], 0.0]
    axis = v_cross(from_u, to_u)
    s = math.sqrt((1.0 + cos_t) * 2.0)
    inv_s = 1.0 / s
    return quat_norm([axis[0] * inv_s, axis[1] * inv_s, axis[2] * inv_s, s * 0.5])


def quat_rot_vec(q, v):
    qv = [v[0], v[1], v[2], 0.0]
    res = quat_mul(quat_mul(q, qv), quat_conj(q))
    return [res[0], res[1], res[2]]


def mat4_inv_trs(pos, quat_xyzw):
    inv_q = quat_conj(quat_xyzw)
    qx, qy, qz, qw = inv_q
    c0 = [1.0 - 2.0 * (qy * qy + qz * qz), 2.0 * (qx * qy + qz * qw), 2.0 * (qx * qz - qy * qw)]
    c1 = [2.0 * (qx * qy - qz * qw), 1.0 - 2.0 * (qx * qx + qz * qz), 2.0 * (qy * qz + qx * qw)]
    c2 = [2.0 * (qx * qz + qy * qw), 2.0 * (qy * qz - qx * qw), 1.0 - 2.0 * (qx * qx + qy * qy)]
    t = quat_rot_vec(inv_q, [-pos[0], -pos[1], -pos[2]])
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


def compute_smooth_normals(positions: list[list[float]], faces_v: list[tuple[int, ...]]) -> list[list[float]]:
    normals = [[0.0, 0.0, 0.0] for _ in range(len(positions))]
    for face in faces_v:
        for k in range(1, len(face) - 1):
            i0, i1, i2 = face[0], face[k], face[k + 1]
            e1 = v_sub(positions[i1], positions[i0])
            e2 = v_sub(positions[i2], positions[i0])
            fn = v_cross(e1, e2)
            for idx in (i0, i1, i2):
                normals[idx][0] += fn[0]
                normals[idx][1] += fn[1]
                normals[idx][2] += fn[2]
    return [v_norm(n) for n in normals]


def capsule_geometry(
    start: list[float],
    end: list[float],
    radius_m: float,
    segments: int = 12,
    cap_rings: int = 4,
    end_radius_m: float | None = None,
    front_hint: list[float] | None = None,
    width_scale: float = 1.0,
    depth_scale: float = 1.0,
) -> tuple[list[tuple[list[float], list[float]]], list[tuple[int, int, int]]]:
    """Capsule from start to end (a sphere when they meet): (position, normal) vertices and triangles.

    end_radius_m tapers it (the end cap has that radius). width_scale / depth_scale stretch the cross-section across
    and along front_hint (made perpendicular to the axis), for flat or oval parts such as the chest and hands.
    """
    end_radius_m = radius_m if end_radius_m is None else end_radius_m
    axis = v_sub(end, start)
    length = v_len(axis)
    up = v_norm(axis) if length > 1e-6 else [0.0, 1.0, 0.0]
    hint = front_hint if front_hint is not None else ([0.0, 0.0, 1.0] if abs(up[2]) < 0.9 else [1.0, 0.0, 0.0])
    along = sum(hint[k] * up[k] for k in range(3))
    front = v_norm([hint[k] - along * up[k] for k in range(3)])
    side = v_cross(up, front)
    # Rings from the bottom pole to the top pole: (center, radius, latitude angle from the equator).
    rings: list[tuple[list[float], float, float]] = []
    for ring in range(cap_rings + 1):
        rings.append((start, radius_m, -0.5 * math.pi + 0.5 * math.pi * ring / cap_rings))
    for ring in range(cap_rings + 1):
        rings.append((end, end_radius_m, 0.5 * math.pi * ring / cap_rings))
    vertices: list[tuple[list[float], list[float]]] = []
    for center, radius, latitude in rings:
        for segment in range(segments):
            longitude = 2.0 * math.pi * segment / segments
            across = math.cos(latitude) * math.cos(longitude)
            forward = math.cos(latitude) * math.sin(longitude)
            rise = math.sin(latitude)
            position = [
                center[k] + radius * (across * width_scale * side[k] + forward * depth_scale * front[k] + rise * up[k])
                for k in range(3)
            ]
            normal = v_norm(
                [across / width_scale * side[k] + forward / depth_scale * front[k] + rise * up[k] for k in range(3)]
            )
            vertices.append((position, normal))
    triangles: list[tuple[int, int, int]] = []
    for ring in range(len(rings) - 1):
        for segment in range(segments):
            a = ring * segments + segment
            b = ring * segments + (segment + 1) % segments
            c = a + segments
            d = b + segments
            triangles.append((a, c, b))
            triangles.append((b, c, d))
    return vertices, triangles


def clip_attributions(data_clips: dict) -> str:
    """LICENSE.txt lines for the motion capture clips (CC BY sources must be credited)."""
    if not data_clips:
        return ""
    lines = ["", "Animation clips from motion capture (retargeted by scripts/retarget_humanoid_clips.py):"]
    for name, clip in data_clips.items():
        lines.append(f"- {name}: {clip['source']} ({clip['license']})")
    return "\n".join(lines) + "\n"


def main() -> None:
    repo_root = pathlib.Path(__file__).resolve().parent.parent
    # Downloaded CC0 MPFB2 source data, kept beside the GLB it produces (gitignored, re-fetched on demand).
    cache_dir = repo_root / "content" / "models" / "mpfb2_human" / "source"
    out_dir = repo_root / "content" / "models" / "mpfb2_human"
    out_dir.mkdir(parents=True, exist_ok=True)
    ensure_raw_files(cache_dir)

    # 1. Parse base.obj (positions in decimeters, UVs, and named groups)
    raw_verts: list[list[float]] = []
    raw_uvs: list[list[float]] = []
    group_faces: dict[str, list[list[tuple[int, int]]]] = {}
    group_vert_sets: dict[str, set[int]] = {}
    cur_group = "default"

    with open(cache_dir / "base.obj", encoding="utf-8") as f:
        for line in f:
            if line.startswith("v "):
                p = line.split()
                raw_verts.append([float(p[1]), float(p[2]), float(p[3])])
            elif line.startswith("vt "):
                p = line.split()
                raw_uvs.append([float(p[1]), 1.0 - float(p[2])])
            elif line.startswith("g "):
                cur_group = line.split()[1].strip()
                group_faces.setdefault(cur_group, [])
                group_vert_sets.setdefault(cur_group, set())
            elif line.startswith("f "):
                toks = line.split()[1:]
                poly: list[tuple[int, int]] = []
                for t in toks:
                    sp = t.split("/")
                    vi = int(sp[0]) - 1
                    ti = (int(sp[1]) - 1) if len(sp) > 1 and sp[1] else 0
                    poly.append((vi, ti))
                    group_vert_sets.setdefault(cur_group, set()).add(vi)
                group_faces.setdefault(cur_group, []).append(poly)

    # 2. Bake MPFB2 adult young male macro targets onto raw_verts (still in decimeters)
    macro_recipes = [
        ("male_avg.target.gz", 0.85),
        ("cauc_male.target.gz", 0.50),
        ("asian_male.target.gz", 0.50),
    ]
    for tgt_file, weight in macro_recipes:
        deltas = load_target_gz(cache_dir / tgt_file, weight)
        for vi, (dx, dy, dz) in deltas.items():
            if 0 <= vi < len(raw_verts):
                raw_verts[vi][0] += dx
                raw_verts[vi][1] += dy
                raw_verts[vi][2] += dz

    # Convert decimeters -> meters (+Y Up, +Z Forward) and ground soles at Y = 0.0!
    body_min_y_dm = min(v[1] for v in raw_verts[:13380])
    tights_min_y_dm = min(raw_verts[vi][1] for vi in group_vert_sets["helper-tights"])
    floor_y_dm = min(body_min_y_dm, tights_min_y_dm)

    verts_m = [[v[0] * 0.1, (v[1] - floor_y_dm) * 0.1, v[2] * 0.1] for v in raw_verts]

    all_polys_v = [tuple(vi for vi, _ in poly) for fs in group_faces.values() for poly in fs]
    smooth_normals = compute_smooth_normals(verts_m, all_polys_v)

    # 3. Build 53-bone MPFB2 Game-Engine skeleton from rig.game_engine.json & joint-* cubes
    rig_json = json.loads((cache_dir / "rig.game_engine.json").read_text(encoding="utf-8"))
    weights_json = json.loads((cache_dir / "weights.game_engine.json").read_text(encoding="utf-8"))["weights"]

    def resolve_endpoint(ep: dict) -> list[float]:
        strat = ep.get("strategy", "")
        if strat == "CUBE":
            cname = ep["cube_name"]
            if cname == "joint-ground":
                return [0.0, 0.0, 0.0]
            cverts = group_vert_sets.get(cname)
            if cverts:
                inv = 1.0 / len(cverts)
                return [
                    sum(verts_m[i][0] for i in cverts) * inv,
                    sum(verts_m[i][1] for i in cverts) * inv,
                    sum(verts_m[i][2] for i in cverts) * inv,
                ]
        elif strat in ("MEAN", "VERTEX"):
            vidxs = ep.get("vertex_indices", [])
            if isinstance(vidxs, int):
                vidxs = [vidxs]
            if vidxs:
                inv = 1.0 / len(vidxs)
                return [
                    sum(verts_m[i][0] for i in vidxs) * inv,
                    sum(verts_m[i][1] for i in vidxs) * inv,
                    sum(verts_m[i][2] for i in vidxs) * inv,
                ]
        dp = ep.get("default_position", [0.0, 0.0, 0.0])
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

    bone_index_map = {name: idx for idx, name in enumerate(ordered_bones)}
    bone_parent_idx: list[int] = []
    bone_world_pos: list[list[float]] = []
    bone_world_rot: list[list[float]] = []

    for bname in ordered_bones:
        bdesc = rig_json[bname]
        pname = bdesc.get("parent", "")
        bone_parent_idx.append(bone_index_map[pname] if pname and pname in bone_index_map else -1)
        head_p = resolve_endpoint(bdesc["head"])
        tail_p = resolve_endpoint(bdesc["tail"])
        if bname == "Root":
            head_p = [0.0, 0.0, 0.0]
            rot_q = [0.0, 0.0, 0.0, 1.0]
        else:
            y_axis = v_norm(v_sub(tail_p, head_p))
            hint = [0.0, 0.0, 1.0] if abs(y_axis[2]) < 0.92 else [1.0, 0.0, 0.0]
            x_axis = v_norm(v_cross(y_axis, hint))
            z_axis = v_norm(v_cross(x_axis, y_axis))
            rot_q = mat3_to_quat_xyzw(x_axis, y_axis, z_axis)
        bone_world_pos.append(head_p)
        bone_world_rot.append(rot_q)

    # Local bind transforms for all 53 joints
    bone_bind_local_t: list[list[float]] = []
    bone_bind_local_r: list[list[float]] = []
    for bidx in range(len(ordered_bones)):
        pidx = bone_parent_idx[bidx]
        if pidx >= 0:
            inv_pq = quat_conj(bone_world_rot[pidx])
            lt = quat_rot_vec(inv_pq, v_sub(bone_world_pos[bidx], bone_world_pos[pidx]))
            lr = quat_norm(quat_mul(inv_pq, bone_world_rot[bidx]))
        else:
            lt = list(bone_world_pos[bidx])
            lr = list(bone_world_rot[bidx])
        bone_bind_local_t.append(lt)
        bone_bind_local_r.append(lr)

    # Per-vertex top-4 skinning weights across all 19,158 base.obj vertices
    vert_influences: list[list[tuple[int, float]]] = [[] for _ in range(len(verts_m))]
    hand_bone_indices = {
        bone_index_map[b]
        for b in ordered_bones
        if b.startswith(("hand_", "thumb_", "index_", "middle_", "ring_", "pinky_"))
    }
    for bname, pairs in weights_json.items():
        if bname not in bone_index_map:
            continue
        bidx = bone_index_map[bname]
        for vi, w in pairs:
            if 0 <= vi < len(vert_influences) and w > 1e-5:
                vert_influences[vi].append((bidx, float(w)))

    pelvis_idx = bone_index_map.get("pelvis", 0)
    head_idx = bone_index_map.get("head", 0)
    vert_j4: list[tuple[int, int, int, int]] = []
    vert_w4: list[tuple[float, float, float, float]] = []
    is_hand_vert = [False] * len(verts_m)

    for vi in range(len(verts_m)):
        infs = sorted(vert_influences[vi], key=lambda x: x[1], reverse=True)[:4]
        if not infs:
            fallback_b = head_idx if verts_m[vi][1] > 1.35 else pelvis_idx
            infs = [(fallback_b, 1.0)]
        hand_w = sum(w for bi, w in infs if bi in hand_bone_indices)
        if hand_w > 0.25:
            is_hand_vert[vi] = True
        tot = sum(w for _, w in infs)
        infs = [(bi, w / tot) for bi, w in infs]
        while len(infs) < 4:
            infs.append((0, 0.0))
        vert_j4.append((infs[0][0], infs[1][0], infs[2][0], infs[3][0]))
        vert_w4.append((infs[0][1], infs[1][1], infs[2][1], infs[3][1]))

    # 4. Prepare facial expression Morph Targets (in meters, indexed by base.obj vertex index)
    blink_l_d = load_target_gz(cache_dir / "blink_l.target.gz", 0.1)
    blink_r_d = load_target_gz(cache_dir / "blink_r.target.gz", 0.1)
    smile_d = load_target_gz(cache_dir / "smile.target.gz", 0.1)
    open_d = load_target_gz(cache_dir / "mouth_open.target.gz", 0.1)
    sad_d = load_target_gz(cache_dir / "mouth_sad.target.gz", 0.1)
    brow_l_d = load_target_gz(cache_dir / "brow_down_l.target.gz", 0.1)
    brow_r_d = load_target_gz(cache_dir / "brow_down_r.target.gz", 0.1)

    angry_d: dict[int, tuple[float, float, float]] = dict(brow_l_d)
    for vi, d in brow_r_d.items():
        prev = angry_d.get(vi, (0.0, 0.0, 0.0))
        angry_d[vi] = (prev[0] + d[0], prev[1] + d[1], prev[2] + d[2])

    morph_defs: list[tuple[str, dict[int, tuple[float, float, float]]]] = [
        ("eyeBlinkLeft", blink_l_d),
        ("eyeBlinkRight", blink_r_d),
        ("Happy", smile_d),
        ("Angry", angry_d),
        ("Sad", sad_d),
        ("jawOpen", open_d),
    ]

    # 5. Assemble clean clothed modular submeshes
    submeshes = (
        "skin",
        "shirt",
        "pants",
        "shoes",
        "hair",
        "eyes",
        "teeth",
        "wristband",
        "mannequin",
        "capsule_center",
        "capsule_left",
        "capsule_right",
        "capsule_center_front",
        "capsule_left_front",
        "capsule_right_front",
    )
    submesh_tris: dict[str, list[tuple[int, int, int]]] = {k: [] for k in submeshes}
    vert_remap: dict[tuple[str, int, int], int] = {}
    out_verts: dict[str, list[tuple]] = {k: [] for k in submeshes}

    def emit_poly(bucket: str, poly: list[tuple[int, int]], inflate_m: float = 0.0, custom_uv_fn=None) -> None:
        local_idxs: list[int] = []
        for vi, ti in poly:
            key = (bucket, vi, ti if custom_uv_fn is None else vi)
            idx = vert_remap.get(key)
            if idx is None:
                base_p = verts_m[vi]
                nrm = smooth_normals[vi]
                pos = [
                    base_p[0] + nrm[0] * inflate_m,
                    base_p[1] + nrm[1] * inflate_m,
                    base_p[2] + nrm[2] * inflate_m,
                ]
                uv = (
                    custom_uv_fn(base_p)
                    if custom_uv_fn is not None
                    else (raw_uvs[ti] if 0 <= ti < len(raw_uvs) else [0.5, 0.5])
                )
                idx = len(out_verts[bucket])
                vert_remap[key] = idx
                out_verts[bucket].append((pos, nrm, uv, vert_j4[vi], vert_w4[vi], vi))
            local_idxs.append(idx)
        for k in range(1, len(local_idxs) - 1):
            submesh_tris[bucket].append((local_idxs[0], local_idxs[k], local_idxs[k + 1]))

    for poly in group_faces.get("body", []):
        vis = [vi for vi, _ in poly]
        avg_y = sum(verts_m[i][1] for i in vis) / len(vis)
        if avg_y >= 1.385 or any(is_hand_vert[i] for i in vis):
            emit_poly("skin", poly, 0.0)

    hand_l_pos = bone_world_pos[bone_index_map["hand_l"]]
    for poly in group_faces.get("helper-tights", []):
        vis = [vi for vi, _ in poly]
        avg_y = sum(verts_m[i][1] for i in vis) / len(vis)
        if avg_y >= 0.91:
            emit_poly("shirt", poly, 0.0060)
        if 0.125 <= avg_y <= 0.965:
            emit_poly("pants", poly, 0.0028)
        if avg_y < 0.145:
            emit_poly("shoes", poly, 0.0065)
        cx = sum(verts_m[i][0] for i in vis) / len(vis)
        cy = sum(verts_m[i][1] for i in vis) / len(vis)
        cz = sum(verts_m[i][2] for i in vis) / len(vis)
        if v_len(v_sub([cx, cy, cz], hand_l_pos)) < 0.11:
            emit_poly("wristband", poly, 0.0095)

    for poly in group_faces.get("body", []):
        vis = [vi for vi, _ in poly]
        avg_y = sum(verts_m[i][1] for i in vis) / len(vis)
        avg_z = sum(verts_m[i][2] for i in vis) / len(vis)
        avg_abs_x = sum(abs(verts_m[i][0]) for i in vis) / len(vis)
        is_crown = avg_y >= 1.612 and avg_z < 0.145
        is_side_back = (avg_y >= 1.555 and avg_z < 0.045) or (avg_y >= 1.480 and avg_z < -0.015)
        is_temple = avg_y >= 1.575 and avg_abs_x >= 0.064 and avg_z < 0.080
        if is_crown or is_side_back or is_temple:
            emit_poly("hair", poly, 0.0075)

    # Standard mannequin: every body face (no clothes cut-outs) plus the eyeballs, so no part is missing.
    for poly in group_faces.get("body", []):
        emit_poly("mannequin", poly, 0.0)
    for eye_grp in ("helper-l-eye", "helper-r-eye"):
        for poly in group_faces.get(eye_grp, []):
            emit_poly("mannequin", poly, 0.0)

    for eye_grp in ("helper-l-eye", "helper-r-eye"):
        e_verts = list(group_vert_sets.get(eye_grp, []))
        if not e_verts:
            continue
        ecx = sum(verts_m[i][0] for i in e_verts) / len(e_verts)
        ecy = sum(verts_m[i][1] for i in e_verts) / len(e_verts)
        eradius = max(
            1e-4,
            max(math.hypot(verts_m[i][0] - ecx, verts_m[i][1] - ecy) for i in e_verts),
        )

        def eye_uv(p, cx=ecx, cy=ecy, r=eradius):
            u = 0.5 + ((p[0] - cx) / (2.15 * r))
            v = 0.5 - ((p[1] - cy) / (2.15 * r))
            return [max(0.01, min(0.99, u)), max(0.01, min(0.99, v))]

        for poly in group_faces.get(eye_grp, []):
            emit_poly("eyes", poly, 0.0, eye_uv)

    for teeth_grp in ("helper-upper-teeth", "helper-lower-teeth", "helper-tongue"):
        for poly in group_faces.get(teeth_grp, []):
            emit_poly("teeth", poly, 0.0)

    # 5b. Capsule mannequin: one rigid shape per bone (left side blue, right side orange, centre gray), so joint
    # angles read at a glance in captures. Limbs taper from the body outward and the torso, head and hands have oval
    # cross-sections, for roughly human proportions. Round shapes hide a bone's twist about its own axis, so the half
    # of each shape that faces the character's front in the bind pose (+Z; +Y for parts along Z: feet) is a lighter
    # shade: twist and head facing show without anything sticking out.
    def emit_capsule(
        bone: str,
        start: list[float],
        end: list[float],
        radius_m: float,
        end_radius_m: float | None = None,
        width_scale: float = 1.0,
        depth_scale: float = 1.0,
    ) -> None:
        bucket = "capsule_left" if bone.endswith("_l") else "capsule_right" if bone.endswith("_r") else "capsule_center"
        joints = [bone_index_map[bone], 0, 0, 0]
        axis = v_sub(end, start)
        axis = v_norm(axis) if v_len(axis) > 1e-6 else [0.0, 1.0, 0.0]
        front = [0.0, 0.0, 1.0]
        if abs(axis[2]) > 0.8:
            front = [0.0, 1.0, 0.0]
        along = sum(front[k] * axis[k] for k in range(3))
        front = v_norm([front[k] - along * axis[k] for k in range(3)])
        vertices, triangles = capsule_geometry(
            start,
            end,
            radius_m,
            end_radius_m=end_radius_m,
            front_hint=front,
            width_scale=width_scale,
            depth_scale=depth_scale,
        )
        for shade in (bucket, bucket + "_front"):
            base = len(out_verts[shade])
            for position, normal in vertices:
                out_verts[shade].append((position, normal, [0.5, 0.5], joints, [1.0, 0.0, 0.0, 0.0], -1))
            for a, b, c in triangles:
                facing = sum((vertices[a][1][k] + vertices[b][1][k] + vertices[c][1][k]) * front[k] for k in range(3))
                if (facing > 0.0) == (shade != bucket):
                    submesh_tris[shade].append((base + a, base + b, base + c))

    def joint_position(bone: str) -> list[float]:
        return bone_world_pos[bone_index_map[bone]]

    def emit_segment(bone: str, child: str, radius_m: float, end_radius_m: float | None = None, **shape) -> None:
        emit_capsule(bone, joint_position(bone), joint_position(child), radius_m, end_radius_m, **shape)

    def emit_tip(bone: str, parent: str, radius_m: float) -> None:
        # A leaf bone continues its parent's direction for 80% of the parent's length.
        start = joint_position(bone)
        reach = v_sub(start, joint_position(parent))
        emit_capsule(bone, start, v_add(start, [0.8 * c for c in reach]), radius_m)

    torso = {"width_scale": 1.35, "depth_scale": 0.8}
    emit_segment("pelvis", "spine_01", 0.115, 0.105, **torso)
    emit_capsule("pelvis", joint_position("thigh_l"), joint_position("thigh_r"), 0.09)
    emit_segment("spine_01", "spine_02", 0.1, 0.11, **torso)
    emit_segment("spine_02", "spine_03", 0.11, 0.125, **torso)
    emit_segment("spine_03", "neck_01", 0.125, 0.07, width_scale=1.45, depth_scale=0.8)
    emit_segment("neck_01", "head", 0.045, 0.04)
    head_center = v_add(joint_position("head"), [0.0, 0.06, 0.02])
    emit_capsule(
        "head",
        v_add(head_center, [0.0, -0.012, 0.0]),
        v_add(head_center, [0.0, 0.012, 0.0]),
        0.082,
        width_scale=0.92,
        depth_scale=1.08,
    )
    for side in ("l", "r"):
        emit_segment(f"clavicle_{side}", f"upperarm_{side}", 0.045, 0.042)
        emit_segment(f"upperarm_{side}", f"lowerarm_{side}", 0.05, 0.039)
        emit_segment(f"lowerarm_{side}", f"hand_{side}", 0.041, 0.03)
        # Hands lie flat (palm down in the bind pose): thin vertically, wide front to back.
        emit_segment(f"hand_{side}", f"middle_01_{side}", 0.03, 0.028, width_scale=0.55, depth_scale=1.45)
        for finger in ("thumb", "index", "middle", "ring", "pinky"):
            emit_segment(f"{finger}_01_{side}", f"{finger}_02_{side}", 0.011, 0.01)
            emit_segment(f"{finger}_02_{side}", f"{finger}_03_{side}", 0.01, 0.009)
            emit_tip(f"{finger}_03_{side}", f"{finger}_02_{side}", 0.009)
        emit_segment(f"thigh_{side}", f"calf_{side}", 0.085, 0.056)
        emit_segment(f"calf_{side}", f"foot_{side}", 0.058, 0.038)
        # Sole on the ground (y = 0): the ball and toe shapes sit at their radius.
        ball = joint_position(f"ball_{side}")
        ball_on_ground = [ball[0], 0.03, ball[2]]
        emit_capsule(f"foot_{side}", joint_position(f"foot_{side}"), ball_on_ground, 0.038, 0.032, width_scale=1.25)
        emit_capsule(
            f"ball_{side}", ball_on_ground, v_add(ball_on_ground, [0.0, 0.0, 0.06]), 0.03, 0.026, width_scale=1.2
        )

    # 6. Serialize binary GLB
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
        bv_idx = len(buffer_views)
        buffer_views.append(bv)
        return bv_idx

    def push_accessor(bv_idx: int, comp_type: int, count: int, acc_type: str, vmin=None, vmax=None) -> int:
        acc: dict = {
            "bufferView": bv_idx,
            "componentType": comp_type,
            "count": count,
            "type": acc_type,
        }
        if vmin is not None:
            acc["min"] = vmin
        if vmax is not None:
            acc["max"] = vmax
        idx = len(accessors)
        accessors.append(acc)
        return idx

    eye_png = build_eye_png(128)
    eye_img_bv = push_bytes(eye_png)

    ibm_floats: list[float] = []
    for bidx in range(len(ordered_bones)):
        ibm_floats.extend(mat4_inv_trs(bone_world_pos[bidx], bone_world_rot[bidx]))
    ibm_bv = push_bytes(struct.pack(f"<{len(ibm_floats)}f", *ibm_floats))
    ibm_acc = push_accessor(ibm_bv, 5126, len(ordered_bones), "MAT4")

    materials = [
        {
            "name": "MpfbSkin",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.76, 0.46, 0.34, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.58,
            },
        },
        {
            "name": "MpfbCasualJacket",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.10, 0.24, 0.46, 1.0],
                "metallicFactor": 0.02,
                "roughnessFactor": 0.70,
            },
        },
        {
            "name": "MpfbChinoPants",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.12, 0.13, 0.17, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.80,
            },
        },
        {
            "name": "MpfbSneakers",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.78, 0.80, 0.84, 1.0],
                "metallicFactor": 0.05,
                "roughnessFactor": 0.48,
            },
        },
        {
            "name": "MpfbHair",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.06, 0.04, 0.03, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.72,
            },
        },
        {
            "name": "MpfbEyes",
            "pbrMetallicRoughness": {
                "baseColorTexture": {"index": 0},
                "baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.14,
            },
        },
        {
            "name": "MpfbTeeth",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.90, 0.86, 0.82, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.35,
            },
        },
        {
            "name": "MpfbCrimsonJacket",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.62, 0.10, 0.12, 1.0],
                "metallicFactor": 0.04,
                "roughnessFactor": 0.62,
            },
        },
        {
            "name": "MpfbWristbandSteel",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.22, 0.24, 0.28, 1.0],
                "metallicFactor": 0.82,
                "roughnessFactor": 0.28,
            },
        },
        {
            "name": "MpfbMannequin",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.62, 0.63, 0.65, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.55,
            },
        },
        {
            "name": "MpfbCapsuleCenter",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.62, 0.63, 0.65, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.6,
            },
        },
        {
            "name": "MpfbCapsuleLeft",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.16, 0.38, 0.85, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.6,
            },
        },
        {
            "name": "MpfbCapsuleRight",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.92, 0.45, 0.12, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.6,
            },
        },
        {
            "name": "MpfbCapsuleCenterFront",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.9, 0.91, 0.92, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.6,
            },
        },
        {
            "name": "MpfbCapsuleLeftFront",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.56, 0.72, 1.0, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.6,
            },
        },
        {
            "name": "MpfbCapsuleRightFront",
            "pbrMetallicRoughness": {
                "baseColorFactor": [1.0, 0.8, 0.58, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.6,
            },
        },
    ]
    default_mat_slot = {
        "skin": 0,
        "shirt": 1,
        "pants": 2,
        "shoes": 3,
        "hair": 4,
        "eyes": 5,
        "teeth": 6,
        "wristband": 8,
        "mannequin": 9,
        "capsule_center": 10,
        "capsule_left": 11,
        "capsule_right": 12,
        "capsule_center_front": 13,
        "capsule_left_front": 14,
        "capsule_right_front": 15,
    }

    def build_gltf_mesh(
        mesh_name: str, buckets: list[str], include_morphs: bool, material_override: int | None = None
    ) -> dict:
        primitives: list[dict] = []
        for bkt in buckets:
            vlist = out_verts[bkt]
            tlist = submesh_tris[bkt]
            if not vlist or not tlist:
                continue
            vcount = len(vlist)
            pos_flat = [c for v in vlist for c in v[0]]
            nrm_flat = [c for v in vlist for c in v[1]]
            uv_flat = [c for v in vlist for c in v[2]]
            jnt_flat = [c for v in vlist for c in v[3]]
            wgt_flat = [c for v in vlist for c in v[4]]
            idx_flat = [c for tri in tlist for c in tri]

            p_min = [min(v[0][ax] for v in vlist) for ax in range(3)]
            p_max = [max(v[0][ax] for v in vlist) for ax in range(3)]

            pos_acc = push_accessor(
                push_bytes(struct.pack(f"<{len(pos_flat)}f", *pos_flat), 34962),
                5126,
                vcount,
                "VEC3",
                p_min,
                p_max,
            )
            nrm_acc = push_accessor(
                push_bytes(struct.pack(f"<{len(nrm_flat)}f", *nrm_flat), 34962),
                5126,
                vcount,
                "VEC3",
            )
            uv_acc = push_accessor(
                push_bytes(struct.pack(f"<{len(uv_flat)}f", *uv_flat), 34962),
                5126,
                vcount,
                "VEC2",
            )
            jnt_acc = push_accessor(
                push_bytes(struct.pack(f"<{len(jnt_flat)}H", *jnt_flat), 34962),
                5123,
                vcount,
                "VEC4",
            )
            wgt_acc = push_accessor(
                push_bytes(struct.pack(f"<{len(wgt_flat)}f", *wgt_flat), 34962),
                5126,
                vcount,
                "VEC4",
            )
            idx_acc = push_accessor(
                push_bytes(struct.pack(f"<{len(idx_flat)}I", *idx_flat), 34963),
                5125,
                len(idx_flat),
                "SCALAR",
            )

            prim: dict = {
                "attributes": {
                    "POSITION": pos_acc,
                    "NORMAL": nrm_acc,
                    "TEXCOORD_0": uv_acc,
                    "JOINTS_0": jnt_acc,
                    "WEIGHTS_0": wgt_acc,
                },
                "indices": idx_acc,
                "material": material_override if material_override is not None else default_mat_slot[bkt],
            }

            if include_morphs:
                targets_arr: list[dict] = []
                for _, delta_map in morph_defs:
                    sp_indices: list[int] = []
                    sp_values: list[float] = []
                    d_min = [0.0, 0.0, 0.0]
                    d_max = [0.0, 0.0, 0.0]
                    for local_vi, vrec in enumerate(vlist):
                        orig_vi = vrec[5]
                        d = delta_map.get(orig_vi)
                        if d is not None and (abs(d[0]) > 1e-5 or abs(d[1]) > 1e-5 or abs(d[2]) > 1e-5):
                            sp_indices.append(local_vi)
                            sp_values.extend(d)
                            for ax in range(3):
                                d_min[ax] = min(d_min[ax], d[ax])
                                d_max[ax] = max(d_max[ax], d[ax])

                    acc_idx = len(accessors)
                    if sp_indices:
                        sp_idx_bv = push_bytes(struct.pack(f"<{len(sp_indices)}I", *sp_indices))
                        sp_val_bv = push_bytes(struct.pack(f"<{len(sp_values)}f", *sp_values))
                        accessors.append(
                            {
                                "componentType": 5126,
                                "count": vcount,
                                "type": "VEC3",
                                "min": d_min,
                                "max": d_max,
                                "sparse": {
                                    "count": len(sp_indices),
                                    "indices": {"bufferView": sp_idx_bv, "componentType": 5125},
                                    "values": {"bufferView": sp_val_bv},
                                },
                            }
                        )
                    else:
                        zero_bv = push_bytes(bytes(vcount * 12))
                        accessors.append(
                            {
                                "bufferView": zero_bv,
                                "componentType": 5126,
                                "count": vcount,
                                "type": "VEC3",
                                "min": [0.0, 0.0, 0.0],
                                "max": [0.0, 0.0, 0.0],
                            }
                        )
                    targets_arr.append({"POSITION": acc_idx})
                prim["targets"] = targets_arr

            primitives.append(prim)

        mesh_obj: dict = {"name": mesh_name, "primitives": primitives}
        if include_morphs:
            mesh_obj["extras"] = {"targetNames": [m[0] for m in morph_defs]}
            mesh_obj["weights"] = [0.0 for _ in morph_defs]
        return mesh_obj

    # 8 modular skinned meshes:
    # - mesh_0..mesh_4 form the default clothed Mpfb2Human prefab in scenes[0]
    # - mesh_5 (crimson jacket) & mesh_6 (steel wristband) are extra modular variants!
    # - mesh_7 is the standard mannequin (whole body, mat_9), used by samples and tests
    # - mesh_8 is the capsule mannequin (one rigid capsule per bone), for reading joint angles in captures
    meshes = [
        build_gltf_mesh("MpfbHeadAndBody", ["skin", "eyes", "teeth"], include_morphs=True),
        build_gltf_mesh("MpfbCasualJacket", ["shirt"], include_morphs=False),
        build_gltf_mesh("MpfbChinoPants", ["pants"], include_morphs=False),
        build_gltf_mesh("MpfbSneakers", ["shoes"], include_morphs=False),
        build_gltf_mesh("MpfbHair", ["hair"], include_morphs=False),
        build_gltf_mesh("MpfbCrimsonJacket", ["shirt"], include_morphs=False, material_override=7),
        build_gltf_mesh("MpfbWristband", ["wristband"], include_morphs=False, material_override=8),
        build_gltf_mesh("MpfbMannequin", ["mannequin"], include_morphs=False),
        build_gltf_mesh(
            "MpfbCapsuleMannequin",
            [
                "capsule_center",
                "capsule_left",
                "capsule_right",
                "capsule_center_front",
                "capsule_left_front",
                "capsule_right_front",
            ],
            include_morphs=False,
        ),
    ]

    children_map: dict[int, list[int]] = {i: [] for i in range(len(ordered_bones))}
    for bidx in range(len(ordered_bones)):
        pidx = bone_parent_idx[bidx]
        if pidx >= 0:
            children_map[pidx].append(bidx)

    nodes: list[dict] = []
    for bidx, bname in enumerate(ordered_bones):
        node_obj: dict = {
            "name": bname,
            "translation": bone_bind_local_t[bidx],
            "rotation": bone_bind_local_r[bidx],
        }
        if children_map[bidx]:
            node_obj["children"] = children_map[bidx]
        nodes.append(node_obj)

    scene_mesh_node_indices: list[int] = []
    default_mesh_names = [
        "MpfbBodyNode",
        "MpfbJacketNode",
        "MpfbPantsNode",
        "MpfbShoesNode",
        "MpfbHairNode",
    ]
    body_node_idx = len(nodes)
    for m_idx, n_name in enumerate(default_mesh_names):
        n_idx = len(nodes)
        nodes.append({"name": n_name, "mesh": m_idx, "skin": 0})
        scene_mesh_node_indices.append(n_idx)

    # Extra modular variant nodes (registered for skinning in GltfCooker, omitted from default scene)
    nodes.append({"name": "MpfbCrimsonJacketNode", "mesh": 5, "skin": 0})
    nodes.append({"name": "MpfbWristbandNode", "mesh": 6, "skin": 0})
    nodes.append({"name": "MpfbMannequinNode", "mesh": 7, "skin": 0})
    nodes.append({"name": "MpfbCapsuleMannequinNode", "mesh": 8, "skin": 0})

    # 7. Calibrate T-pose model rotations (matching HumanoidAutoMapper.cpp) & bake 13 humanoid clips!
    bone_tpose_rot = [list(q) for q in bone_world_rot]
    cos_4deg = math.cos(math.radians(4.0))

    def calibrate_segment(
        parent_name: str, child_name: str, ideal_dir: list[float], accum_swing: list[float]
    ) -> list[float]:
        p_i = bone_index_map[parent_name]
        c_i = bone_index_map[child_name]
        raw_seg = v_sub(bone_world_pos[c_i], bone_world_pos[p_i])
        seg_len = v_len(raw_seg)
        if seg_len <= 1e-4:
            bone_tpose_rot[p_i] = quat_norm(quat_mul(accum_swing, bone_world_rot[p_i]))
            return accum_swing
        rot_dir = v_norm(quat_rot_vec(accum_swing, [raw_seg[0] / seg_len, raw_seg[1] / seg_len, raw_seg[2] / seg_len]))
        cos_ang = max(-1.0, min(1.0, v_dot(rot_dir, ideal_dir)))
        total_swing = accum_swing
        if cos_ang < cos_4deg:
            extra = shortest_arc_quat(rot_dir, ideal_dir)
            total_swing = quat_norm(quat_mul(extra, accum_swing))
        bone_tpose_rot[p_i] = quat_norm(quat_mul(total_swing, bone_world_rot[p_i]))
        return total_swing

    ident_q = [0.0, 0.0, 0.0, 1.0]
    lu_s = calibrate_segment("upperarm_l", "lowerarm_l", [1.0, 0.0, 0.0], ident_q)
    ll_s = calibrate_segment("lowerarm_l", "hand_l", [1.0, 0.0, 0.0], lu_s)
    bone_tpose_rot[bone_index_map["hand_l"]] = quat_norm(quat_mul(ll_s, bone_world_rot[bone_index_map["hand_l"]]))

    ru_s = calibrate_segment("upperarm_r", "lowerarm_r", [-1.0, 0.0, 0.0], ident_q)
    rl_s = calibrate_segment("lowerarm_r", "hand_r", [-1.0, 0.0, 0.0], ru_s)
    bone_tpose_rot[bone_index_map["hand_r"]] = quat_norm(quat_mul(rl_s, bone_world_rot[bone_index_map["hand_r"]]))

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
    pelvis_bind_pos = bone_world_pos[pelvis_idx]
    hips_scale = pelvis_bind_pos[1] / 0.94

    def make_clip(name: str, duration: float, num_samples: int, pose_fn, morph_fn=None) -> dict:
        times = [duration * i / (num_samples - 1) for i in range(num_samples)]
        t_bv = push_bytes(struct.pack(f"<{len(times)}f", *times))
        t_acc = push_accessor(t_bv, 5126, len(times), "SCALAR", [times[0]], [times[-1]])

        pelvis_trans_samples: list[list[float]] = []
        joint_rot_samples: list[list[list[float]]] = [[] for _ in range(len(ordered_bones))]

        for s_idx, t in enumerate(times):
            ph = s_idx / (num_samples - 1)
            hips_pos, rot_dict = pose_fn(t, ph)

            scaled_delta = [
                hips_pos[0] * hips_scale,
                (hips_pos[1] - 0.94) * hips_scale,
                hips_pos[2] * hips_scale,
            ]
            pelvis_trans_samples.append(
                [
                    pelvis_bind_pos[0] + scaled_delta[0],
                    pelvis_bind_pos[1] + scaled_delta[1],
                    pelvis_bind_pos[2] + scaled_delta[2],
                ]
            )

            # 1) Accumulate T-pose model-space rotation deltas down the humanoid hierarchy
            delta_model = [ident_q for _ in range(len(ordered_bones))]
            target_model_rot = [ident_q for _ in range(len(ordered_bones))]

            for bidx, bname in enumerate(ordered_bones):
                pidx = bone_parent_idx[bidx]
                parent_delta = delta_model[pidx] if pidx >= 0 else ident_q
                vrm_name = mpfb_to_vrm.get(bname)
                local_delta = rot_dict.get(vrm_name, ident_q) if vrm_name else ident_q
                cur_delta = quat_norm(quat_mul(parent_delta, local_delta))
                delta_model[bidx] = cur_delta

                parent_model_r = target_model_rot[pidx] if pidx >= 0 else ident_q
                if bidx in mapped_bone_indices:
                    anim_model_r = quat_norm(quat_mul(cur_delta, bone_tpose_rot[bidx]))
                    local_r = quat_norm(quat_mul(quat_conj(parent_model_r), anim_model_r))
                    target_model_rot[bidx] = anim_model_r
                else:
                    local_r = bone_bind_local_r[bidx]
                    target_model_rot[bidx] = quat_norm(quat_mul(parent_model_r, local_r))
                joint_rot_samples[bidx].append(local_r)

        samplers: list[dict] = []
        channels: list[dict] = []

        # Emit pelvis translation channel
        pt_flat = [c for v in pelvis_trans_samples for c in v]
        pt_acc = push_accessor(push_bytes(struct.pack(f"<{len(pt_flat)}f", *pt_flat)), 5126, len(times), "VEC3")
        s_i = len(samplers)
        samplers.append({"input": t_acc, "output": pt_acc, "interpolation": "LINEAR"})
        channels.append({"sampler": s_i, "target": {"node": pelvis_idx, "path": "translation"}})

        # Emit rotation channels for joints that deviate from bind pose
        for bidx in range(len(ordered_bones)):
            bind_q = bone_bind_local_r[bidx]
            deviates = any(
                abs(q[0] * bind_q[0] + q[1] * bind_q[1] + q[2] * bind_q[2] + q[3] * bind_q[3]) < 0.999995
                for q in joint_rot_samples[bidx]
            )
            if not deviates:
                continue
            rq_flat = [c for q in joint_rot_samples[bidx] for c in q]
            rq_acc = push_accessor(push_bytes(struct.pack(f"<{len(rq_flat)}f", *rq_flat)), 5126, len(times), "VEC4")
            s_i = len(samplers)
            samplers.append({"input": t_acc, "output": rq_acc, "interpolation": "LINEAR"})
            channels.append({"sampler": s_i, "target": {"node": bidx, "path": "rotation"}})

        if morph_fn is not None:
            w_flat: list[float] = []
            for s_idx, t in enumerate(times):
                w6 = morph_fn(t, s_idx / (num_samples - 1))
                assert len(w6) == len(morph_defs)
                w_flat.extend(w6)
            w_acc = push_accessor(push_bytes(struct.pack(f"<{len(w_flat)}f", *w_flat)), 5126, len(w_flat), "SCALAR")
            s_i = len(samplers)
            samplers.append({"input": t_acc, "output": w_acc, "interpolation": "LINEAR"})
            channels.append({"sampler": s_i, "target": {"node": body_node_idx, "path": "weights"}})

        return {"name": name, "samplers": samplers, "channels": channels}

    def relaxed_arms(l_fwd: float = 0.0, r_fwd: float = 0.0, elbow: float = 0.25) -> dict:
        return {
            "leftUpperArm": quat_euler_xyz(l_fwd, 0.0, -1.22),
            "rightUpperArm": quat_euler_xyz(r_fwd, 0.0, 1.22),
            "leftLowerArm": quat_euler_xyz(-elbow, 0.25, 0.0),
            "rightLowerArm": quat_euler_xyz(-elbow, -0.25, 0.0),
        }

    def pose_idle(t: float, ph: float):
        a = ph * 2.0 * math.pi
        rots = relaxed_arms(0.05 * math.sin(a), -0.05 * math.sin(a), 0.20)
        rots["spine"] = quat_euler_xyz(0.02 * math.sin(a), 0.03 * math.cos(a), 0.0)
        rots["head"] = quat_euler_xyz(-0.02 * math.sin(a), -0.03 * math.cos(a), 0.0)
        return [0.0, 0.94 + 0.012 * math.sin(a), 0.0], rots

    def idle_morphs(t: float, ph: float):
        # Quick natural blink pulse around phase 0.50 across the 6 ARKit/MPFB2 morph targets
        blink = max(0.0, 1.0 - abs(ph - 0.5) / 0.08)
        return [blink, blink, 0.12, 0.0, 0.0, 0.0]

    def pose_walk_fwd(t: float, ph: float):
        a = ph * 2.0 * math.pi
        s = math.sin(a)
        c = math.cos(a)
        rots = relaxed_arms(0.38 * s, -0.38 * s, 0.35)
        rots["leftUpperLeg"] = quat_euler_xyz(-0.48 * s, 0.0, 0.0)
        rots["rightUpperLeg"] = quat_euler_xyz(0.48 * s, 0.0, 0.0)
        rots["leftLowerLeg"] = quat_euler_xyz(max(0.05, 0.65 * c), 0.0, 0.0)
        rots["rightLowerLeg"] = quat_euler_xyz(max(0.05, -0.65 * c), 0.0, 0.0)
        rots["leftFoot"] = quat_euler_xyz(0.18 * s, 0.0, 0.0)
        rots["rightFoot"] = quat_euler_xyz(-0.18 * s, 0.0, 0.0)
        rots["spine"] = quat_euler_xyz(0.05, -0.08 * s, 0.0)
        return [0.0, 0.93 + 0.022 * abs(c), 0.0], rots

    def pose_walk_back(t: float, ph: float):
        hips, rots = pose_walk_fwd(t, 1.0 - ph)
        rots["spine"] = quat_euler_xyz(-0.04, 0.06 * math.sin(ph * 2.0 * math.pi), 0.0)
        return hips, rots

    def pose_strafe(sign_x: float):
        def _fn(t: float, ph: float):
            a = ph * 2.0 * math.pi
            s = math.sin(a)
            rots = relaxed_arms(0.15 * s, -0.15 * s, 0.35)
            rots["leftUpperLeg"] = quat_euler_xyz(
                -0.15 * s, 0.0, 0.32 * max(0.0, s * sign_x) - 0.12 * max(0.0, -s * sign_x)
            )
            rots["rightUpperLeg"] = quat_euler_xyz(
                0.15 * s, 0.0, -0.32 * max(0.0, -s * sign_x) + 0.12 * max(0.0, s * sign_x)
            )
            rots["leftLowerLeg"] = quat_euler_xyz(0.35 * max(0.0, math.cos(a)), 0.0, 0.0)
            rots["rightLowerLeg"] = quat_euler_xyz(0.35 * max(0.0, -math.cos(a)), 0.0, 0.0)
            rots["chest"] = quat_euler_xyz(0.04, -0.10 * sign_x, -0.06 * sign_x)
            return [0.0, 0.92 + 0.02 * abs(s), 0.0], rots

        return _fn

    def pose_run_fwd(t: float, ph: float):
        a = ph * 2.0 * math.pi
        s = math.sin(a)
        c = math.cos(a)
        rots = relaxed_arms(0.85 * s, -0.85 * s, 1.15)
        rots["leftUpperLeg"] = quat_euler_xyz(-0.88 * s, 0.0, 0.0)
        rots["rightUpperLeg"] = quat_euler_xyz(0.88 * s, 0.0, 0.0)
        rots["leftLowerLeg"] = quat_euler_xyz(max(0.12, 1.25 * c), 0.0, 0.0)
        rots["rightLowerLeg"] = quat_euler_xyz(max(0.12, -1.25 * c), 0.0, 0.0)
        rots["spine"] = quat_euler_xyz(0.16, -0.14 * s, 0.0)
        rots["chest"] = quat_euler_xyz(0.08, -0.10 * s, 0.0)
        return [0.0, 0.90 + 0.045 * abs(c), 0.0], rots

    def pose_jump(t: float, ph: float):
        arc = math.sin(ph * math.pi)
        rots = {
            "leftUpperArm": quat_euler_xyz(-0.55 * arc, 0.0, -0.75),
            "rightUpperArm": quat_euler_xyz(-0.55 * arc, 0.0, 0.75),
            "leftLowerArm": quat_euler_xyz(-0.55, 0.0, 0.0),
            "rightLowerArm": quat_euler_xyz(-0.55, 0.0, 0.0),
            "leftUpperLeg": quat_euler_xyz(-0.65 * arc, 0.0, 0.0),
            "rightUpperLeg": quat_euler_xyz(-0.40 * arc, 0.0, 0.0),
            "leftLowerLeg": quat_euler_xyz(0.95 * arc, 0.0, 0.0),
            "rightLowerLeg": quat_euler_xyz(0.65 * arc, 0.0, 0.0),
            "spine": quat_euler_xyz(0.12 * arc, 0.0, 0.0),
        }
        return [0.0, 0.94 + 0.08 * arc, 0.0], rots

    def pose_sit_driving(t: float, ph: float):
        breathe = 0.02 * math.sin(ph * 2.0 * math.pi)
        rots = {
            "spine": quat_euler_xyz(-0.10 + breathe, 0.0, 0.0),
            "chest": quat_euler_xyz(0.08, 0.0, 0.0),
            "leftUpperLeg": quat_euler_xyz(-1.32, 0.08, 0.06),
            "rightUpperLeg": quat_euler_xyz(-1.32, -0.08, -0.06),
            "leftLowerLeg": quat_euler_xyz(1.18, 0.0, 0.0),
            "rightLowerLeg": quat_euler_xyz(1.18, 0.0, 0.0),
            "leftUpperArm": quat_euler_xyz(-0.82, 0.22, -0.65),
            "rightUpperArm": quat_euler_xyz(-0.82, -0.22, 0.65),
            "leftLowerArm": quat_euler_xyz(-0.52, 0.0, 0.0),
            "rightLowerArm": quat_euler_xyz(-0.52, 0.0, 0.0),
        }
        return [0.0, 0.56, -0.05], rots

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
        inv = 1.0 - (ph * ph * (3.0 - 2.0 * ph))
        rots = relaxed_arms(-0.9 * inv, -0.9 * inv, 1.1 * inv + 0.2)
        rots["hips"] = quat_euler_xyz(1.45 * inv, 0.0, 0.0)
        rots["spine"] = quat_euler_xyz(0.35 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["leftUpperLeg"] = quat_euler_xyz(-0.8 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["rightUpperLeg"] = quat_euler_xyz(-0.5 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["leftLowerLeg"] = quat_euler_xyz(1.1 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["rightLowerLeg"] = quat_euler_xyz(0.8 * math.sin(ph * math.pi), 0.0, 0.0)
        return [0.0, 0.18 * inv + 0.94 * (1.0 - inv), 0.0], rots

    def pose_get_up_back(t: float, ph: float):
        inv = 1.0 - (ph * ph * (3.0 - 2.0 * ph))
        rots = relaxed_arms(0.6 * inv, 0.6 * inv, 0.9 * inv + 0.2)
        rots["hips"] = quat_euler_xyz(-1.45 * inv, 0.0, 0.0)
        rots["spine"] = quat_euler_xyz(0.55 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["leftUpperLeg"] = quat_euler_xyz(-0.9 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["rightUpperLeg"] = quat_euler_xyz(-0.9 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["leftLowerLeg"] = quat_euler_xyz(1.3 * math.sin(ph * math.pi), 0.0, 0.0)
        rots["rightLowerLeg"] = quat_euler_xyz(1.3 * math.sin(ph * math.pi), 0.0, 0.0)
        return [0.0, 0.18 * inv + 0.94 * (1.0 - inv), 0.0], rots

    # Motion capture clips retargeted by scripts/retarget_humanoid_clips.py replace the procedural clip of the same
    # name; clips with new names are added after the procedural ones.
    clips_dir = out_dir / "clips"
    data_clips = {}
    for path in sorted(clips_dir.glob("*.json.gz")):
        data_clips[path.name.removesuffix(".json.gz")] = json.loads(gzip.decompress(path.read_bytes()))

    def data_pose_fn(clip: dict):
        frames = clip["frames"]
        last = len(frames) - 1

        def _fn(t: float, ph: float):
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
                rots[bone] = quat_norm([qa[k] + (sign * qb[k] - qa[k]) * alpha for k in range(4)])
            return hips, rots

        return _fn

    def clip_or_data(name: str, duration: float, num_samples: int, pose_fn, morph_fn=None) -> dict:
        clip = data_clips.get(name)
        if clip is None:
            return make_clip(name, duration, num_samples, pose_fn, morph_fn)
        frame_count = len(clip["frames"])
        return make_clip(name, (frame_count - 1) / clip["fps"], frame_count, data_pose_fn(clip), morph_fn)

    procedural = [
        ("Idle", 1.6, 17, pose_idle, idle_morphs),
        ("WalkFwd", 1.0, 17, pose_walk_fwd, None),
        ("WalkBack", 1.0, 17, pose_walk_back, None),
        ("StrafeLeft", 0.9, 15, pose_strafe(1.0), None),
        ("StrafeRight", 0.9, 15, pose_strafe(-1.0), None),
        ("RunFwd", 0.68, 17, pose_run_fwd, None),
        ("Jump", 0.80, 13, pose_jump, None),
        ("SitDriving", 1.20, 13, pose_sit_driving, None),
        ("WaveUpperBody", 1.20, 17, pose_wave_upper, None),
        ("HitAdditive", 0.40, 9, pose_hit_additive, None),
        ("RollRootMotion", 0.80, 17, pose_roll_root_motion, None),
        ("GetUpFront", 0.70, 15, pose_get_up_front, None),
        ("GetUpBack", 0.70, 15, pose_get_up_back, None),
    ]
    animations = [clip_or_data(*entry) for entry in procedural]
    procedural_names = {entry[0] for entry in procedural}
    for name, clip in data_clips.items():
        if name not in procedural_names:
            frame_count = len(clip["frames"])
            animations.append(make_clip(name, (frame_count - 1) / clip["fps"], frame_count, data_pose_fn(clip)))

    gltf_root = {
        "asset": {
            "version": "2.0",
            "generator": "PlanaEngine MPFB2 Official CC0 Builder",
            "copyright": "CC0 1.0 Universal (MakeHuman / MPFB2 Community)",
        },
        "scene": 0,
        "scenes": [{"name": "Mpfb2Human", "nodes": [0, *scene_mesh_node_indices]}],
        "nodes": nodes,
        "skins": [
            {
                "name": "MpfbGameEngineRig",
                "skeleton": 0,
                "joints": list(range(len(ordered_bones))),
                "inverseBindMatrices": ibm_acc,
            }
        ],
        "images": [{"bufferView": eye_img_bv, "mimeType": "image/png", "name": "MpfbEyeIris"}],
        "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
        "textures": [{"sampler": 0, "source": 0}],
        "materials": materials,
        "meshes": meshes,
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

    total_len = 12 + 8 + len(json_bytes) + 8 + len(bin_blob)
    out_glb = out_dir / "mpfb2_human.glb"
    with open(out_glb, "wb") as f:
        f.write(struct.pack("<III", 0x46546C67, 2, total_len))
        f.write(struct.pack("<II", len(json_bytes), 0x4E4F534A))
        f.write(json_bytes)
        f.write(struct.pack("<II", len(bin_blob), 0x004E4942))
        f.write(bin_blob)

    (out_dir / "LICENSE.txt").write_text(
        "mpfb2_human.glb\n"
        "License: CC0 1.0 Universal (Public Domain)\n"
        "Source: MakeHuman / MPFB2 (https://github.com/makehumancommunity/mpfb2)\n"
        "Rig: MPFB2 Game-Engine 53-bone humanoid + MPFB2 expression targets + 13 calibrated clips.\n"
        + clip_attributions(data_clips),
        encoding="utf-8",
    )
    print(
        f"[mpfb2] Wrote {out_glb} ({out_glb.stat().st_size / 1024:.1f} KB, "
        f"{len(ordered_bones)} bones, {len(meshes)} meshes, {len(animations)} clips)"
    )


if __name__ == "__main__":
    main()
