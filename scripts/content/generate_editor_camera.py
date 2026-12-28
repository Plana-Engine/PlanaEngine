#!/usr/bin/env python3
"""Generates the editor camera preview model (CC0, fully procedural, standard library only).

Output (deterministic, re-runnable):
  engine/content/editor/models/editor_camera/editor_camera.gltf + .bin

A lightweight multi-material cinema camera used to visualize scene camera entities in the Editor viewport.
Written facing +Z (standard glTF convention); plana_cooker turns it 180 degrees about +Y so the flared matte box
faces local -Z (core::Axis::Forward) and the two film reels sit on +Y.

Usage: python scripts/content/generate_editor_camera.py
"""

import math
import os
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gltf_kit import MeshBuilder, pbr, write_gltf  # noqa: E402
from no_arguments import refuse_arguments  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
MODEL_DIRECTORY = os.path.join(ROOT, "engine", "content", "editor", "models", "editor_camera")


def sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def cross(a, b):
    return (
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    )


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def normalize(v):
    length = math.sqrt(dot(v, v))
    if length < 1e-8:
        return (0.0, 1.0, 0.0)
    return (v[0] / length, v[1] / length, v[2] / length)


def add_polygon(mesh, corners, normal, uvs):
    """Adds a convex flat polygon wound counter-clockwise when viewed from `normal`."""
    n = normalize(normal)
    base = len(mesh.positions)
    for p, uv in zip(corners, uvs, strict=True):
        mesh.vertex(p, n, uv)
    face = cross(sub(corners[1], corners[0]), sub(corners[2], corners[0]))
    reverse = dot(face, n) < 0.0
    for i in range(1, len(corners) - 1):
        if reverse:
            mesh.indices.extend((base, base + i + 1, base + i))
        else:
            mesh.indices.extend((base, base + i, base + i + 1))


def add_quad(mesh, corners, normal):
    add_polygon(mesh, corners, normal, ((0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)))


def add_box(mesh, p_min, p_max):
    x0, y0, z0 = p_min
    x1, y1, z1 = p_max
    add_quad(mesh, ((x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)), (0.0, 0.0, 1.0))
    add_quad(mesh, ((x1, y0, z0), (x0, y0, z0), (x0, y1, z0), (x1, y1, z0)), (0.0, 0.0, -1.0))
    add_quad(mesh, ((x1, y0, z1), (x1, y0, z0), (x1, y1, z0), (x1, y1, z1)), (1.0, 0.0, 0.0))
    add_quad(mesh, ((x0, y0, z0), (x0, y0, z1), (x0, y1, z1), (x0, y1, z0)), (-1.0, 0.0, 0.0))
    add_quad(mesh, ((x0, y1, z1), (x1, y1, z1), (x1, y1, z0), (x0, y1, z0)), (0.0, 1.0, 0.0))
    add_quad(mesh, ((x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1)), (0.0, -1.0, 0.0))


def add_frustum_z(mesh, back_z, front_z, back_min, back_max, front_min, front_max):
    b0 = (back_min[0], back_min[1], back_z)
    b1 = (back_max[0], back_min[1], back_z)
    b2 = (back_max[0], back_max[1], back_z)
    b3 = (back_min[0], back_max[1], back_z)
    f0 = (front_min[0], front_min[1], front_z)
    f1 = (front_max[0], front_min[1], front_z)
    f2 = (front_max[0], front_max[1], front_z)
    f3 = (front_min[0], front_max[1], front_z)

    def side(a, b, c, d):
        add_quad(mesh, (a, b, c, d), cross(sub(b, a), sub(c, a)))

    add_quad(mesh, (f0, f1, f2, f3), (0.0, 0.0, 1.0))
    add_quad(mesh, (b1, b0, b3, b2), (0.0, 0.0, -1.0))
    side(b1, f1, f2, b2)
    side(f0, b0, b3, f3)
    side(b3, b2, f2, f3)
    side(f0, f1, b1, b0)


def add_cylinder(mesh, center, axis, tangent_u, tangent_v, radius, half_length, segments=20):
    cx, cy, cz = center
    ax, ay, az = axis
    ux, uy, uz = tangent_u
    vx, vy, vz = tangent_v
    positive_end = (cx + ax * half_length, cy + ay * half_length, cz + az * half_length)
    negative_end = (cx - ax * half_length, cy - ay * half_length, cz - az * half_length)
    positive_ring = []
    negative_ring = []
    cap_uvs = []
    for i in range(segments):
        angle = 2.0 * math.pi * i / segments
        ca, sa = math.cos(angle), math.sin(angle)
        ox = (ux * ca + vx * sa) * radius
        oy = (uy * ca + vy * sa) * radius
        oz = (uz * ca + vz * sa) * radius
        positive_ring.append((positive_end[0] + ox, positive_end[1] + oy, positive_end[2] + oz))
        negative_ring.append((negative_end[0] + ox, negative_end[1] + oy, negative_end[2] + oz))
        cap_uvs.append((0.5 + 0.5 * ca, 0.5 + 0.5 * sa))

    add_polygon(mesh, positive_ring, axis, cap_uvs)
    add_polygon(mesh, negative_ring, (-ax, -ay, -az), cap_uvs)

    for i in range(segments):
        nxt = (i + 1) % segments
        u0 = i / segments
        u1 = (i + 1) / segments
        n0 = normalize(sub(positive_ring[i], positive_end))
        n1 = normalize(sub(positive_ring[nxt], positive_end))
        base = len(mesh.positions)
        mesh.vertex(negative_ring[i], n0, (u0, 0.0))
        mesh.vertex(positive_ring[i], n0, (u0, 1.0))
        mesh.vertex(positive_ring[nxt], n1, (u1, 1.0))
        mesh.vertex(negative_ring[nxt], n1, (u1, 0.0))
        face = cross(sub(positive_ring[i], negative_ring[i]), sub(positive_ring[nxt], negative_ring[i]))
        average_normal = (n0[0] + n1[0], n0[1] + n1[1], n0[2] + n1[2])
        if dot(face, average_normal) < 0.0:
            mesh.indices.extend((base, base + 2, base + 1, base, base + 3, base + 2))
        else:
            mesh.indices.extend((base, base + 1, base + 2, base, base + 2, base + 3))


def build_primitives():
    """Returns (material_name, MeshBuilder) pairs sized directly in meters (facing +Z)."""
    body = MeshBuilder()
    # Main camera housing + rear eyepiece.
    add_box(body, (-0.088, -0.098, -0.198), (0.088, 0.078, 0.088))
    add_box(body, (-0.033, -0.022, -0.275), (0.033, 0.044, -0.198))

    matte_box = MeshBuilder()
    # Flared rectangular lens hood pointing toward +Z.
    add_frustum_z(matte_box, 0.154, 0.275, (-0.060, -0.060), (0.060, 0.038), (-0.120, -0.098), (0.120, 0.078))

    metal = MeshBuilder()
    # Cylindrical lens barrel + reel center hubs.
    add_cylinder(metal, (0.0, -0.011, 0.121), (0.0, 0.0, 1.0), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), 0.055, 0.033, 18)
    add_cylinder(metal, (0.0, 0.160, 0.022), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0), 0.030, 0.044, 14)
    add_cylinder(metal, (0.0, 0.160, -0.154), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0), 0.030, 0.044, 14)

    reels = MeshBuilder()
    # Front and rear top cinema film reels (+Y).
    add_cylinder(reels, (0.0, 0.160, 0.022), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0), 0.082, 0.038, 22)
    add_cylinder(reels, (0.0, 0.160, -0.154), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0), 0.082, 0.038, 22)

    lens_glass = MeshBuilder()
    # Glossy optical lens disc recessed at the front of the matte box.
    add_cylinder(lens_glass, (0.0, -0.011, 0.273), (0.0, 0.0, 1.0), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), 0.058, 0.004, 18)

    tally = MeshBuilder()
    # Small red recording tally LED on the front-top face of the body.
    add_box(tally, (-0.018, 0.046, 0.086), (0.018, 0.066, 0.094))

    return [
        ("EditorCamera_Body", body),
        ("EditorCamera_MatteBox", matte_box),
        ("EditorCamera_Metal", metal),
        ("EditorCamera_Reels", reels),
        ("EditorCamera_LensGlass", lens_glass),
        ("EditorCamera_Tally", tally),
    ]


def build_materials():
    return {
        "EditorCamera_Body": pbr((0.08, 0.10, 0.13), 0.20, 0.48),
        "EditorCamera_MatteBox": pbr((0.025, 0.028, 0.035), 0.10, 0.72),
        "EditorCamera_Metal": pbr((0.42, 0.45, 0.50), 0.85, 0.28),
        "EditorCamera_Reels": pbr((0.14, 0.18, 0.24), 0.35, 0.40),
        "EditorCamera_LensGlass": pbr((0.06, 0.22, 0.42), 0.15, 0.06),
        "EditorCamera_Tally": pbr((0.75, 0.08, 0.06), 0.0, 0.25),
    }


def main():
    meshes = [("EditorCamera", build_primitives())]
    write_gltf(MODEL_DIRECTORY, "editor_camera", "EditorCamera", meshes, build_materials())
    print(f"[generate_editor_camera] wrote {MODEL_DIRECTORY}")


if __name__ == "__main__":
    refuse_arguments(__doc__)
    main()
