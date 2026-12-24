#!/usr/bin/env python3
"""Generates the broken stone that Mesh particles draw as grit and rubble (CC0, standard library only).

Output (deterministic, re-runnable): content/models/rock_chip/rock_chip.gltf + .bin

Usage: python scripts/content/generate_rock_chip.py
"""

import itertools
import math
import os
import random

from generate_editor_camera import ROOT, MeshBuilder, cross, dot, normalize, pbr, sub, write_gltf

MODEL_DIRECTORY = os.path.join(ROOT, "content", "models", "rock_chip")
FRACTURE_COUNT = 15
PROPORTIONS = (1.0, 0.72, 0.56)


def fracture_planes(random_generator):
    planes = []
    while len(planes) < FRACTURE_COUNT:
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


def build_stone():
    planes = fracture_planes(random.Random(11))
    faces = [[] for _ in planes]
    for triple in itertools.combinations(range(len(planes)), 3):
        corner = corner_of([planes[index] for index in triple])
        if corner and all(dot(normal, corner) <= distance + 1e-6 for normal, distance in planes):
            for index in triple:
                faces[index].append(tuple(c * p for c, p in zip(corner, PROPORTIONS, strict=True)))

    reach = 2.0 * max(abs(c) for face in faces for corner in face for c in corner)
    stone = MeshBuilder()
    for (normal, _), face in zip(planes, faces, strict=True):
        if len(face) < 3:
            continue
        corners = [tuple(c / reach for c in corner) for corner in face]
        facing = normalize(tuple(n / p for n, p in zip(normal, PROPORTIONS, strict=True)))
        center = tuple(sum(axis) / len(corners) for axis in zip(*corners, strict=True))
        along = normalize(sub(corners[0], center))
        across = cross(facing, along)
        corners.sort(key=lambda p: math.atan2(dot(sub(p, center), across), dot(sub(p, center), along)))
        uvs = [(0.5 + dot(sub(p, center), along), 0.5 + dot(sub(p, center), across)) for p in corners]
        stone.polygon(corners, facing, uvs)
    return stone


def main():
    parts = [("RockChip", build_stone())]
    write_gltf(
        MODEL_DIRECTORY, "RockChip", parts, {"RockChip": pbr((1.0, 1.0, 1.0), 0.0, 0.95)}, "generate_rock_chip.py"
    )
    print(f"[generate_rock_chip] wrote {MODEL_DIRECTORY}")


if __name__ == "__main__":
    main()
