# SPDX-License-Identifier: GPL-3.0-or-later
"""Closed solids. Every function returns a new Blender object in the open scene."""

import math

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


def extruded(outline, start, end, along="X"):
    """A plate cut along `outline`, points that run around it once. They lie in (y, z) along X, else in (x, y)."""

    def place(point, level):
        return (level, *point) if along == "X" else (*point, level)

    return solid_from_rings(lambda t: [place(point, start + t * (end - start)) for point in outline], 1)


def circle(center, radius, corner_count=64):
    angles = np.arange(corner_count) * 2.0 * math.pi / corner_count
    return [(center[0] + radius * math.cos(angle), center[1] + radius * math.sin(angle)) for angle in angles]


def turned(center, profile, corner_count=64):
    """A solid of revolution around an axis along X: `profile` lists (x, radius) from one end to the other."""
    rings = [[(x, *point) for point in circle(center, radius, corner_count)] for x, radius in profile]
    return solid_from_rings(lambda t: rings[round(t * (len(rings) - 1))], len(rings) - 1)


def rod(center, start, end, radius, bevel=0.001):
    return turned(
        center, ((start, radius - bevel), (start + bevel, radius), (end - bevel, radius), (end, radius - bevel))
    )


def tube(path, radius, corner_count=16):
    """Round stock bent along `path`, a list of points; `radius` is one number or one per point."""
    path = np.asarray(path, np.float64)
    radii = np.broadcast_to(radius, len(path))
    tangents = np.gradient(path, axis=0)
    tangents /= np.linalg.norm(tangents, axis=1, keepdims=True)
    side = np.cross(tangents[0], np.eye(3)[np.argmin(np.abs(tangents[0]))])
    angles = np.arange(corner_count) * 2.0 * math.pi / corner_count
    rings = []
    for point, tangent, thickness in zip(path, tangents, radii, strict=True):
        side = side - tangent * (side @ tangent)
        side /= np.linalg.norm(side)
        up = np.cross(tangent, side)
        rings.append([tuple(point + thickness * (math.cos(a) * side + math.sin(a) * up)) for a in angles])
    return solid_from_rings(lambda t: rings[round(t * (len(rings) - 1))], len(rings) - 1)


def gear_outline(center, module, tooth_count, first_tooth_angle):
    """The teeth of a spur gear; a module is the pitch diameter per tooth. Two of the same module mesh when their
    centers are as far apart as both pitch radii."""
    pitch_radius = module * tooth_count / 2.0
    step = 2.0 * math.pi / tooth_count
    # (distance from the pitch circle in modules, half the width of the tooth there as a share of the step)
    flank = ((-1.25, 0.36), (-0.95, 0.315), (-0.4, 0.275), (0.0, 0.235), (0.5, 0.180), (0.9, 0.125), (1.0, 0.10))
    outline = []
    for tooth in range(tooth_count):
        middle = first_tooth_angle + tooth * step
        for side, corners in ((-1.0, flank), (1.0, flank[::-1])):
            for height, half_width in corners:
                angle, radius = middle + side * half_width * step, pitch_radius + height * module
                outline.append((center[0] + radius * math.cos(angle), center[1] + radius * math.sin(angle)))
    return outline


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
