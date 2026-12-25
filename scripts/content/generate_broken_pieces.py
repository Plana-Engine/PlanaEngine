#!/usr/bin/env python3
"""Generates the broken pieces that Mesh particles throw: stone and sheet metal (CC0, standard library only).

Output (deterministic, re-runnable): content/models/<name>/<name>.gltf + .bin for rock_chip and metal_shard

Usage: python scripts/content/generate_broken_pieces.py
"""

import itertools
import math
import os
import random
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from generate_editor_camera import cross, dot, normalize, sub  # noqa: E402
from gltf_kit import MeshBuilder, pbr, write_gltf  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def fracture_planes(random_generator, count):
    planes = []
    while len(planes) < count:
        normal = normalize(tuple(random_generator.gauss(0.0, 1.0) for _ in range(3)))
        if all(dot(normal, other) < 0.86 for other, _ in planes):
            planes.append((normal, random_generator.uniform(0.62, 1.0)))
    return planes


def corner_of(planes):
    (a, da), (b, db), (c, dc) = planes
    determinant = dot(a, cross(b, c))
    if abs(determinant) < 1e-6:
        return None
    terms = zip(cross(b, c), cross(c, a), cross(a, b), strict=True)
    return tuple((da * x + db * y + dc * z) / determinant for x, y, z in terms)


def build_piece(seed, fracture_count, proportions):
    planes = fracture_planes(random.Random(seed), fracture_count)
    faces = [[] for _ in planes]
    for triple in itertools.combinations(range(len(planes)), 3):
        corner = corner_of([planes[index] for index in triple])
        if corner and all(dot(normal, corner) <= distance + 1e-6 for normal, distance in planes):
            for index in triple:
                faces[index].append(tuple(c * p for c, p in zip(corner, proportions, strict=True)))

    reach = 2.0 * max(abs(c) for face in faces for corner in face for c in corner)
    piece = MeshBuilder()
    for (normal, _), face in zip(planes, faces, strict=True):
        if len(face) < 3:
            continue
        corners = [tuple(c / reach for c in corner) for corner in face]
        facing = normalize(tuple(n / p for n, p in zip(normal, proportions, strict=True)))
        center = tuple(sum(axis) / len(corners) for axis in zip(*corners, strict=True))
        along = normalize(sub(corners[0], center))
        across = cross(facing, along)
        corners.sort(key=lambda p: math.atan2(dot(sub(p, center), across), dot(sub(p, center), along)))
        uvs = [(0.5 + dot(sub(p, center), along), 0.5 + dot(sub(p, center), across)) for p in corners]
        first, *others = (piece.vertex(p, facing, uv) for p, uv in zip(corners, uvs, strict=True))
        for left, right in itertools.pairwise(others):
            piece.indices.extend((first, left, right))
    return piece


def write_piece(directory_name, name, mesh, material):
    directory = os.path.join(ROOT, "content", "models", directory_name)
    write_gltf(directory, directory_name, name, [(name, [(name, mesh)])], {name: material})
    print(f"[generate_broken_pieces] wrote {directory}")


def main():
    write_piece("rock_chip", "RockChip", build_piece(11, 15, (1.0, 0.72, 0.56)), pbr((1.0, 1.0, 1.0), 0.0, 0.95))
    write_piece("metal_shard", "MetalShard", build_piece(5, 9, (1.0, 0.5, 0.07)), pbr((1.0, 1.0, 1.0), 1.0, 0.38))


if __name__ == "__main__":
    main()
