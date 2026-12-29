# SPDX-License-Identifier: GPL-3.0-or-later
"""Whether the parts have the sizes their recipe states and hold together, checked in seconds before the long bake."""

import numpy as np
from mathutils import Vector
from mathutils.bvhtree import BVHTree

from . import shapes

SIZE_TOLERANCE_M = 0.004
SIZE_TOLERANCE_SHARE = 0.03  # of the stated size, where that is more
MOST_GAP_M = 0.002  # between two parts that count as touching
MOST_OVERLAP_M = 0.012  # how deep one part may reach into another
GROUND_TOLERANCE_M = 0.01
# Along no edge that a recipe is likely to have. A ray that grazes an edge counts wrong, so both must agree.
RAY_DIRECTIONS = Vector((0.4243, 0.5657, 0.7071)).normalized(), Vector((-0.7382, 0.2461, -0.6281)).normalized()


class _Body:
    def __init__(self, part):
        mesh = part.solid.data
        self.name = part.name
        self.points = shapes.read_points(mesh)
        self.low, self.high = self.points.min(axis=0), self.points.max(axis=0)
        polygons = [tuple(polygon.vertices) for polygon in mesh.polygons]
        self.tree = BVHTree.FromPolygons([Vector(point) for point in self.points], polygons)

    def is_near(self, other):
        return np.all(self.low - MOST_GAP_M <= other.high) and np.all(other.low - MOST_GAP_M <= self.high)

    def has_inside(self, point):
        """A ray out of a closed solid crosses its surface an odd number of times."""
        return all(self._crossing_count(point, direction) % 2 == 1 for direction in RAY_DIRECTIONS)

    def _crossing_count(self, point, direction):
        count = 0
        while (hit := self.tree.ray_cast(point, direction)[0]) is not None:
            count += 1
            point = hit + direction * 1e-6
        return count

    def height_of_points_over(self, other):
        """How far each point lies outside the other part; below 0 inside it."""
        near = np.all((self.points >= other.low - MOST_GAP_M) & (self.points <= other.high + MOST_GAP_M), axis=1)
        heights = []
        for point in self.points[near]:
            distance = other.tree.find_nearest(Vector(point))[3]
            heights.append(-distance if other.has_inside(Vector(point)) else distance)
        return np.array(heights or [np.inf])


def _wrong_size(part):
    places, _ = part.lay_out(shapes.read_points(part.solid.data))
    size = places.max(axis=0) - places.min(axis=0)
    stated = np.array(part.size_m)
    if np.all(np.abs(size - stated) <= np.maximum(SIZE_TOLERANCE_M, stated * SIZE_TOLERANCE_SHARE)):
        return None
    shown = [" x ".join(f"{length * 1000:.0f}" for length in lengths) for lengths in (size, stated)]
    return f"'{part.name}' is {shown[0]} mm (across x along x out), but its recipe says {shown[1]} mm"


def check_assembly(parts):
    """Raises one error with every fault, so that a recipe is fixed in one go."""
    faults = [fault for fault in map(_wrong_size, parts) if fault]
    bodies = [_Body(part) for part in parts]
    group_of = list(range(len(bodies)))
    for first in range(len(bodies)):
        for second in range(first):
            left, right = bodies[first], bodies[second]
            if not left.is_near(right):
                continue
            lowest = min(left.height_of_points_over(right).min(), right.height_of_points_over(left).min())
            if lowest < -MOST_OVERLAP_M:
                faults.append(f"'{left.name}' reaches {-lowest * 1000:.0f} mm into '{right.name}'")
            if lowest <= MOST_GAP_M or left.tree.overlap(right.tree):
                joined, kept = group_of[first], group_of[second]
                group_of = [kept if group == joined else group for group in group_of]
    main_group = max(set(group_of), key=group_of.count)
    faults += [
        f"'{body.name}' floats: it touches no part of the rest"
        for body, group in zip(bodies, group_of, strict=True)
        if group != main_group
    ]
    ground = min(body.low[2] for body in bodies)
    if abs(ground) > GROUND_TOLERANCE_M:
        faults.append(f"the model's lowest point is at {ground * 1000:.0f} mm instead of on the ground, 0 mm")
    if faults:
        raise ValueError("the parts do not fit together:\n  " + "\n  ".join(faults))
    print(f"[make_model] {len(parts)} parts have their sizes and hold together")
