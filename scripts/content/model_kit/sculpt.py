# SPDX-License-Identifier: GPL-3.0-or-later
"""All parts of a model as one dense mesh in numpy arrays, one row per point."""

from collections.abc import Callable
from dataclasses import dataclass
from typing import Any

import bmesh
import bpy
import numpy as np
from scipy.sparse import csr_matrix

from . import shapes
from .assembly import check_assembly


@dataclass(frozen=True)
class Material:
    """`scan` is the key in the recipe's SCANS whose finest bumps the engine repeats over the material up close."""

    name: str  # in the .glb
    scan: str
    detail_strength: float
    detail_grain_m: float = 0.0  # how long the fibers are that the detail is drawn out into, along the parts


@dataclass(frozen=True)
class Part:
    """One piece of the model, such as a single plank.

    `lay_out(points)` gives each point its place on the piece, (across, along, out) in meters with out = 0 on the outer
    face, and the direction of those three axes there. The scans and the UVs follow it, so grain runs along a plank
    whichever way the plank lies.
    """

    name: str
    size_m: tuple[float, float, float]  # across, along, out, as measured on the real thing; check_assembly compares
    solid: Any  # a Blender object, used up by Sculpt
    material: int  # its place in the recipe's MATERIALS
    lay_out: Callable
    point_distance_m: float  # the finest detail the sculpt can hold is about twice this
    triangle_count: int  # in the game
    is_unseen: Callable | None = None  # places -> whether the player never sees them; those faces are left out
    wrap: tuple[float, int] | None = None  # for a band around the model: its length and how many pieces its UVs get
    texel_density: float = 1.0  # above 1 for a small part that the eye goes to
    has_many_sides: bool = False  # such as a gear: the UVs of each side are seen straight on, not folded out


class Sculpt:
    def __init__(self, parts, random_generator):
        check_assembly(parts)
        self.parts = parts
        points, faces, places, axes = [], [], [], []
        self.point_ranges = []
        self.part_faces = []
        count = 0
        for part in parts:
            part_points, part_quads, part_places, part_axes = self._dense_mesh(part)
            points.append(part_points)
            faces.append(part_quads + count)
            places.append(part_places)
            axes.append(part_axes)
            self.point_ranges.append((count, count + len(part_points)))
            self.part_faces.append(part_quads)
            count += len(part_points)
        self.points = np.concatenate(points)
        self.quads = np.concatenate(faces)
        self.axes = np.concatenate(axes)
        self.part_index = np.repeat(np.arange(len(parts)), [len(part_points) for part_points in points])
        self.material = np.array([part.material for part in parts])[self.part_index]
        # Every piece reads another place of the scans and the noise.
        shift = random_generator.uniform(0.0, 9.0, (len(parts), 3)) * (1.0, 1.0, 0.0)
        self.places = np.concatenate(places) + shift[self.part_index]
        self._neighbor_average = self._build_neighbor_average()

    @staticmethod
    def _dense_mesh(part):
        shapes.apply_modifier(part.solid, "REMESH", mode="VOXEL", voxel_size=part.point_distance_m)
        points = shapes.read_points(part.solid.data)
        quads = shapes.read_faces(part.solid.data, 4)
        shapes.remove(part.solid)
        places, axes = part.lay_out(points)
        if part.is_unseen is not None:
            quads = quads[~part.is_unseen(places)[quads].all(axis=1)]
            used = np.zeros(len(points), bool)
            used[quads] = True
            quads = (np.cumsum(used) - 1)[quads]
            points, places, axes = points[used], places[used], axes[used]
        return points, quads, places, axes

    def _build_neighbor_average(self):
        begins = self.quads.T.ravel()
        ends = np.roll(self.quads, -1, axis=1).T.ravel()
        rows, columns = np.r_[begins, ends], np.r_[ends, begins]
        size = len(self.points)
        links = csr_matrix((np.ones(len(rows)), (rows, columns)), shape=(size, size))
        link_counts = np.diff(links.indptr)
        weights = 1.0 / np.repeat(np.maximum(link_counts, 1), link_counts)
        return csr_matrix((weights, links.indices, links.indptr), shape=(size, size))

    def blur(self, values, steps):
        for _ in range(steps):
            values = self._neighbor_average @ values
        return values

    def smooth(self, steps, strength):
        """Rounds the shape; a strength per point rounds some places more, such as worn edges."""
        strength = np.broadcast_to(strength, len(self.points))[:, None]
        for _ in range(steps):
            self.points += (self._neighbor_average @ self.points - self.points) * strength

    def normals(self):
        a, b, c, d = (self.points[self.quads[:, corner]] for corner in range(4))
        face_normals = np.repeat(np.cross(c - a, d - b), 4, axis=0)
        corners = self.quads.ravel()
        summed = [np.bincount(corners, face_normals[:, axis], len(self.points)) for axis in range(3)]
        normals = np.stack(summed, axis=1)
        return normals / (np.linalg.norm(normals, axis=1, keepdims=True) + 1e-20)

    def hollow(self, normals, steps):
        """Meters below the surroundings: above 0 in a crevice, below 0 on an edge. More steps look farther."""
        return ((self.blur(self.points, steps) - self.points) * normals).sum(axis=1)

    def displace(self, normals, heights_m):
        self.points += normals * heights_m[:, None]

    def finish(self):
        """Hands the sculpted shape to Blender; the points no longer move after this."""
        mesh = bpy.data.meshes.new("sculpt")
        mesh.vertices.add(len(self.points))
        mesh.vertices.foreach_set("co", self.points.astype(np.float32).ravel())
        mesh.loops.add(self.quads.size)
        mesh.loops.foreach_set("vertex_index", self.quads.ravel().astype(np.int32))
        mesh.polygons.add(len(self.quads))
        mesh.polygons.foreach_set("loop_start", np.arange(0, self.quads.size, 4, dtype=np.int32))
        mesh.update(calc_edges=True)
        mesh.polygons.foreach_set("use_smooth", np.ones(len(self.quads), bool))
        self.mesh = mesh
        self.object = shapes.add_object(mesh, "sculpt")
        places = mesh.attributes.new("place", "FLOAT_VECTOR", "POINT")
        places.data.foreach_set("vector", self.places.astype(np.float32).ravel())
        self._paint("projection", self._projection_weights())

    def _projection_weights(self):
        """How much each point looks along the axes of its part. The smoothed normal decides: with the sculpted one, a
        scan jumps between sides at every bump and smears like fur."""
        facing = self.blur(self.normals(), 8)
        along_axes = np.abs(np.einsum("ij,ikj->ik", facing, self.axes))
        weights = (along_axes / (np.linalg.norm(along_axes, axis=1, keepdims=True) + 1e-20)) ** 7
        return weights / (weights.sum(axis=1, keepdims=True) + 1e-20)

    def _paint(self, name, channels):
        attribute = self.mesh.color_attributes.new(name, "FLOAT_COLOR", "POINT")
        rgba = np.ones((len(self.points), 4), np.float32)
        rgba[:, : channels.shape[1]] = channels
        attribute.data.foreach_set("color", rgba.ravel())

    def ambient_occlusion(self, distance_m, ground_size_m=2.0):
        """1 in the open, 0 where nothing gets in; the model stands on a ground while it is measured."""
        attribute = self.mesh.color_attributes.new("occlusion", "FLOAT_COLOR", "POINT")
        self.mesh.color_attributes.active_color = attribute
        builder = bmesh.new()
        bmesh.ops.create_grid(builder, x_segments=1, y_segments=1, size=ground_size_m)
        ground = shapes.object_from(builder, "ground")
        scene = bpy.context.scene
        scene.world = bpy.data.worlds.new("world")
        scene.world.light_settings.distance = distance_m
        scene.cycles.samples = 4
        shapes.select(self.object)
        bpy.ops.object.bake(type="AO", target="VERTEX_COLORS")
        shapes.remove(ground)
        rgba = np.empty(len(self.points) * 4, np.float32)
        attribute.data.foreach_get("color", rgba)
        self.occlusion = self.blur(rgba.reshape(-1, 4)[:, 0].astype(np.float64), 3)
        return self.occlusion

    def paint_masks(self, masks):
        """Name -> one value per point, 0 to 1. SurfaceGraph.mask(name) reads them."""
        self.mask_places = {}
        names = list(masks)
        for first in range(0, len(names), 3):
            group = names[first : first + 3]
            attribute_name = f"masks_{first // 3}"
            self._paint(attribute_name, np.stack([masks[name] for name in group], axis=1))
            for channel, name in enumerate(group):
                self.mask_places[name] = (attribute_name, channel)
