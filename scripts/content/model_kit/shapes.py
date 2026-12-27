# SPDX-License-Identifier: GPL-3.0-or-later
"""Closed solids. Every function returns a new Blender object in the open scene."""

import bmesh
import bpy
import numpy as np
from mathutils import Matrix, Vector


def object_from(mesh_builder, name="part"):
    mesh = bpy.data.meshes.new(name)
    mesh_builder.to_mesh(mesh)
    mesh_builder.free()
    return add_object(mesh, name)


def add_object(mesh, name="part"):
    new_object = bpy.data.objects.new(name, mesh)
    bpy.context.scene.collection.objects.link(new_object)
    return new_object


def remove(old_object):
    bpy.data.objects.remove(old_object, do_unlink=True)


def select(active, *others):
    bpy.ops.object.select_all(action="DESELECT")
    for selected in (active, *others):
        selected.select_set(True)
    bpy.context.view_layer.objects.active = active


def apply_modifier(target, kind, **settings):
    select(target)
    modifier = target.modifiers.new("modifier", kind)
    for name, value in settings.items():
        setattr(modifier, name, value)
    bpy.ops.object.modifier_apply(modifier=modifier.name)


def combine(target, tool, operation):
    """`operation` is Blender's UNION, DIFFERENCE or INTERSECT; the tool is used up."""
    apply_modifier(target, "BOOLEAN", object=tool, operation=operation, solver="MANIFOLD")
    remove(tool)


def solid_from_rings(ring_at, ring_count, is_loop=False):
    """`ring_at(t)`, t from 0 to 1, gives the points of one ring, always as many. A loop joins the last ring to the
    first; otherwise both ends are closed with a face."""
    builder = bmesh.new()
    rings = [
        [builder.verts.new(point) for point in ring_at(index / ring_count)]
        for index in range(ring_count if is_loop else ring_count + 1)
    ]
    for index in range(ring_count):
        lower, upper = rings[index], rings[(index + 1) % len(rings)]
        for left in range(len(lower)):
            right = (left + 1) % len(lower)
            builder.faces.new((lower[left], lower[right], upper[right], upper[left]))
    if not is_loop:
        builder.faces.new(rings[0][::-1])
        builder.faces.new(rings[-1])
    bmesh.ops.recalc_face_normals(builder, faces=builder.faces)
    return object_from(builder)


def disc(center, radius, thickness):
    builder = bmesh.new()
    bmesh.ops.create_cone(
        builder,
        cap_ends=True,
        segments=160,
        radius1=radius,
        radius2=radius,
        depth=thickness,
        matrix=Matrix.Translation(center),
    )
    return object_from(builder)


def rounded_box(center, size, edge_radius):
    builder = bmesh.new()
    bmesh.ops.create_cube(builder, size=1.0, matrix=Matrix.Translation(center) @ Matrix.Diagonal((*size, 1.0)))
    bmesh.ops.bevel(builder, geom=builder.edges[:], offset=edge_radius, segments=2, affect="EDGES")
    return object_from(builder)


def ellipsoid(center, radii, turn_around_up=0.0):
    builder = bmesh.new()
    placement = Matrix.Translation(center) @ Matrix.Rotation(turn_around_up, 4, "Z") @ Matrix.Diagonal((*radii, 1.0))
    bmesh.ops.create_uvsphere(builder, u_segments=32, v_segments=16, radius=1.0, matrix=placement)
    return object_from(builder)


def knock_off_chip(target, center, radius, random_generator, corner_count=15):
    """Cuts an angular shard out of the target."""
    builder = bmesh.new()
    for direction in random_generator.normal(size=(corner_count, 3)):
        builder.verts.new(Vector(direction).normalized() * radius * random_generator.uniform(0.8, 1.1))
    bmesh.ops.convex_hull(builder, input=builder.verts)
    inside = [vertex for vertex in builder.verts if not vertex.link_faces]
    bmesh.ops.delete(builder, geom=inside, context="VERTS")
    bmesh.ops.recalc_face_normals(builder, faces=builder.faces)
    bmesh.ops.translate(builder, verts=builder.verts, vec=Vector(center))
    combine(target, object_from(builder), "DIFFERENCE")


def read_points(mesh):
    points = np.empty(len(mesh.vertices) * 3, np.float32)
    mesh.vertices.foreach_get("co", points)
    return points.reshape(-1, 3).astype(np.float64)


def read_faces(mesh, corner_count):
    faces = np.empty(len(mesh.loops), np.int32)
    mesh.loops.foreach_get("vertex_index", faces)
    return faces.reshape(-1, corner_count)
