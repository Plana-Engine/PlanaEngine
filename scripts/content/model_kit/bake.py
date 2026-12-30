# SPDX-License-Identifier: GPL-3.0-or-later
"""The mesh the game draws, with the sculpt's surface baked into its color, normal and occlusion-roughness-metallic
textures, saved as one .glb."""

import contextlib
import multiprocessing
import os
import pathlib
import sys
import tempfile
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass

import bpy
import numpy as np
from PIL import Image
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import connected_components
from scipy.spatial import cKDTree

from . import shapes

FRONT, BACK, LOWER_END, UPPER_END = range(4)
RIM_M = 0.0015  # how far below the outer face the side of a part begins
GAP_M = 0.01  # between two UV islands before they are packed
SIDE_SMOOTHING_STEPS = 2
BURIED_OCCLUSION = 0.01
BURIED_MARGIN = 2
MIN_DENSITY = 0.3  # of the model's average texels per meter
MAX_STRETCHED_SHARE = 0.03
JPEG_QUALITY = 92
SUPERSAMPLING = 2  # baked this many times larger, then averaged: fine bumps would sparkle otherwise
CAGE_M = 0.004  # how far outside the game mesh the bake looks for the sculpt, and how deep from there
RAY_M = 0.008


@dataclass(frozen=True)
class GameMesh:
    object: object
    triangle_count: int
    texels_per_mm: float
    material_of_triangle: np.ndarray
    uv_per_m: dict[int, float]  # material -> how much of the texture one meter takes


def _simplify(points, quads, triangle_count):
    mesh = bpy.data.meshes.new("part")
    mesh.from_pydata(points.tolist(), [], quads.tolist())
    part = shapes.add_object(mesh)
    shapes.apply_modifier(part, "DECIMATE", ratio=min(1.0, triangle_count / (2 * len(quads))))
    shapes.apply_modifier(part, "TRIANGULATE")
    part.data.validate()  # collapsing edges can leave two triangles on the same corners
    simple = shapes.read_points(part.data), shapes.read_faces(part.data, 3)
    shapes.remove(part)
    return simple


def _connected_islands(triangles, charts):
    """Splits each chart where unseen faces were left out, so that the gap takes no room in the texture."""
    corner_charts = np.repeat(charts, 3)
    point_count = triangles.max() + 1
    _, corners = np.unique(corner_charts * point_count + triangles.ravel(), return_inverse=True)
    first, second, third = corners.reshape(-1, 3).T
    links = coo_matrix((np.ones(2 * len(first)), (np.r_[first, first], np.r_[second, third])), (corners.max() + 1,) * 2)
    return connected_components(links, directed=False)[1][first]


def _side_views(points, triangles):
    """Each patch of triangles that look the same way, seen straight on: from X, Y or Z, whichever is nearest. It fits
    any shape, at the price of more seams."""
    corners = points[triangles]
    crosses = np.cross(corners[:, 1] - corners[:, 0], corners[:, 2] - corners[:, 0])
    corner_points = triangles.ravel()
    for _ in range(SIDE_SMOOTHING_STEPS):  # else a rough edge falls into crumbs
        around = [np.bincount(corner_points, np.repeat(crosses[:, axis], 3), len(points)) for axis in range(3)]
        crosses = np.stack(around, axis=1)[triangles].mean(axis=1) * 0.25 + crosses * 0.5
    axis = np.argmax(np.abs(crosses), axis=1)
    looks_forward = np.take_along_axis(crosses, axis[:, None], axis=1)[:, 0] > 0.0
    across, up = np.array([1, 0, 0])[axis], np.array([2, 2, 1])[axis]
    rows = np.arange(len(triangles))[:, None]
    uvs = np.stack([corners[rows, [[0, 1, 2]], across[:, None]], corners[rows, [[0, 1, 2]], up[:, None]]], axis=-1)
    return uvs, _connected_islands(triangles, axis * 2 + looks_forward)


def _lay_out_uvs(part, points, triangles):
    """UVs in meters straight from the places on the part, so nothing can fold or stretch, and the island each triangle
    is in. The sides of a part unfold next to its front."""
    if part.has_many_sides:
        uvs, islands = _side_views(points, triangles)
        return uvs * part.texel_density, islands
    places, axes = part.lay_out(points)
    corners = points[triangles]
    normals = np.cross(corners[:, 1] - corners[:, 0], corners[:, 2] - corners[:, 0])
    facing = np.einsum("ij,ikj->ik", normals, axes[triangles].mean(axis=1))
    facing /= np.linalg.norm(facing, axis=1, keepdims=True) + 1e-20
    side = np.where(facing[:, 2] < -0.55, BACK, FRONT)
    side = np.where(facing[:, 1] < -0.75, LOWER_END, np.where(facing[:, 1] > 0.75, UPPER_END, side))

    across, along, out = (places[triangles][..., axis] for axis in range(3))
    depth = np.maximum(0.0, -out - RIM_M)
    is_face = (side <= BACK)[:, None]
    piece = np.zeros(len(triangles), int)
    if part.wrap is None:
        u = np.where(is_face, across + np.sign(across) * depth, across)
        v = np.where(is_face, along, out)
    else:
        length, piece_count = part.wrap
        piece = np.floor((across.mean(axis=1) % length) / length * piece_count).astype(int)
        center = ((piece + 0.5) * length / piece_count)[:, None]
        u = (across - center + length / 2) % length - length / 2
        v = np.where(is_face, along + np.where(along > places[:, 1].mean(), depth, -depth), out)
    uvs = np.stack([u, v], axis=-1) * part.texel_density
    return uvs, _connected_islands(triangles, side * 16 + piece)


def _pack(uvs, islands):
    """Sets the islands side by side; Blender then packs them. It must not turn them: the detail normal of a material
    has a grain, which runs along the parts."""
    names, island_of = np.unique(islands, return_inverse=True)
    right = 0.0
    for index in range(len(names)):
        inside = island_of == index
        low, high = uvs[inside].min(axis=(0, 1)), uvs[inside].max(axis=(0, 1))
        uvs[inside] += (right - low[0], -low[1])
        right += high[0] - low[0] + GAP_M
    return uvs / right


def _check_uvs(points, triangles, uvs):
    """The UV area and the area in square meters of each triangle. A part with far fewer texels than the others would
    show as a blurred or smeared patch."""
    first, second = uvs[:, 1] - uvs[:, 0], uvs[:, 2] - uvs[:, 0]
    uv_areas = np.abs(first[:, 0] * second[:, 1] - first[:, 1] * second[:, 0]) / 2
    corners = points[triangles]
    areas = np.linalg.norm(np.cross(corners[:, 1] - corners[:, 0], corners[:, 2] - corners[:, 0]), axis=1) / 2
    average = uv_areas.sum() / areas.sum()
    stretched = areas[uv_areas < areas * average * MIN_DENSITY**2].sum() / areas.sum()
    if stretched > MAX_STRETCHED_SHARE:
        raise ValueError(f"{stretched:.0%} of the surface has stretched UVs: check the lay_out of the parts")
    return uv_areas, areas


@contextlib.contextmanager
def _importable_blender():
    """Blender puts its own script folder on the path, whose `bpy` a new process would find instead of the package."""
    path = sys.path.copy()
    sys.path[:] = [folder for folder in path if not pathlib.Path(folder, "bpy", "ops.py").exists()]
    try:
        yield
    finally:
        sys.path[:] = path


def _simplify_parts(sculpt):
    """Blender simplifies on one core, so each core takes a part, the largest first."""
    order = sorted(range(len(sculpt.parts)), key=lambda index: -len(sculpt.part_faces[index]))
    processes = ProcessPoolExecutor(os.cpu_count(), multiprocessing.get_context("spawn"))
    with _importable_blender(), processes:
        running = {}
        for index in order:
            points = sculpt.points[slice(*sculpt.point_ranges[index])]
            triangle_count = sculpt.parts[index].triangle_count
            running[index] = processes.submit(_simplify, points, sculpt.part_faces[index], triangle_count)
        return [running[index].result() for index in range(len(sculpt.parts))]


def _without_buried(points, triangles, sculpt, point_range):
    """Leaves out what lies inside another part, such as a shaft in its bearing: no light gets there, so no eye does."""
    first, end = point_range
    _, nearest = cKDTree(sculpt.points[first:end]).query(points, workers=-1)
    is_buried = sculpt.occlusion[first:end][nearest] < BURIED_OCCLUSION
    for _ in range(BURIED_MARGIN):  # the triangles next to an open one stay, else a dark crevice shows a hole
        is_buried[triangles[~is_buried[triangles].all(axis=1)]] = False
    triangles = triangles[~is_buried[triangles].all(axis=1)]
    used, renumbered = np.unique(triangles, return_inverse=True)
    return points[used], renumbered.reshape(-1, 3)


def make_game_mesh(sculpt, name, texture_size):
    all_points, all_triangles, all_uvs, all_islands, all_materials = [], [], [], [], []
    point_count = island_count = 0
    simple_parts = zip(sculpt.parts, sculpt.point_ranges, _simplify_parts(sculpt), strict=True)
    for part, point_range, (points, triangles) in simple_parts:
        points, triangles = _without_buried(points, triangles, sculpt, point_range)
        uvs, islands = _lay_out_uvs(part, points, triangles)
        all_points.append(points)
        all_triangles.append(triangles + point_count)
        all_uvs.append(uvs)
        all_islands.append(islands + island_count)
        island_count += islands.max() + 1
        all_materials.append(np.full(len(triangles), part.material))
        point_count += len(points)
    points, triangles = np.concatenate(all_points), np.concatenate(all_triangles)
    uvs = _pack(np.concatenate(all_uvs), np.concatenate(all_islands))

    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(points.tolist(), [], triangles.tolist())
    mesh.uv_layers.new(name="UVMap").data.foreach_set("uv", uvs.astype(np.float32).ravel())
    mesh.polygons.foreach_set("use_smooth", np.ones(len(triangles), bool))
    game_object = shapes.add_object(mesh, name)
    shapes.select(game_object)
    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.uv.select_all(action="SELECT")
    bpy.ops.uv.pack_islands(rotate=False, scale=True, margin=0.0012, shape_method="CONCAVE")
    bpy.ops.object.mode_set(mode="OBJECT")

    packed = np.empty(len(mesh.loops) * 2, np.float32)
    mesh.uv_layers.active.data.foreach_get("uv", packed)
    uv_areas, areas = _check_uvs(points, triangles, packed.reshape(-1, 3, 2))
    material_of = np.concatenate(all_materials)
    uv_per_m = {
        int(material): float((uv_areas[material_of == material].sum() / areas[material_of == material].sum()) ** 0.5)
        for material in np.unique(material_of)
    }
    texels_per_mm = float((uv_areas.sum() / areas.sum()) ** 0.5) * texture_size / 1000
    return GameMesh(game_object, len(triangles), texels_per_mm, material_of, uv_per_m)


def _averaged_jpeg(image, texture_size, folder):
    """Full color resolution, unlike Blender's own JPEGs: the channels of a normal or packed map are not colors."""
    size = texture_size * SUPERSAMPLING
    rgba = np.empty(size * size * 4, np.float32)
    image.pixels.foreach_get(rgba)
    blocks = rgba.reshape(texture_size, SUPERSAMPLING, texture_size, SUPERSAMPLING, 4)
    averaged = np.round(blocks.mean(axis=(1, 3))[::-1, :, :3] * 255.0).astype(np.uint8)
    path = pathlib.Path(folder) / f"{image.name}.jpg"
    Image.fromarray(averaged).save(path, quality=JPEG_QUALITY, subsampling=0)
    small = bpy.data.images.load(str(path))
    small.colorspace_settings.name = image.colorspace_settings.name
    small.pack()
    return small


def _bake_images(sculpt, game_mesh, graph, surface, texture_size):
    """Role -> the node that shows the baked image in the game mesh's material."""
    diffuse = graph.add_node("ShaderNodeBsdfDiffuse")
    graph.connect(surface.normal, diffuse.inputs["Normal"])
    emission = graph.add_node("ShaderNodeEmission")
    output = graph.add_node("ShaderNodeOutputMaterial")
    packed = graph.add_node("ShaderNodeCombineColor")
    for channel, value in enumerate((surface.occlusion, surface.roughness, surface.metallic)):
        graph.connect(value, packed.inputs[channel])

    nodes = game_mesh.object.active_material.node_tree.nodes
    baked = {}
    bpy.context.scene.cycles.samples = 1  # for each of the supersampled texels
    for role, color_source in (("normal", None), ("color", surface.color.socket), ("orm", packed.outputs[0])):
        image = bpy.data.images.new(role, texture_size * SUPERSAMPLING, texture_size * SUPERSAMPLING)
        image.colorspace_settings.name = "sRGB" if role == "color" else "Non-Color"
        baked[role] = nodes.new("ShaderNodeTexImage")
        baked[role].image = image
        nodes.active = baked[role]
        if color_source is not None:
            graph.tree.links.new(color_source, emission.inputs[0])
        shown = diffuse if color_source is None else emission
        graph.tree.links.new(shown.outputs[0], output.inputs[0])
        shapes.select(game_mesh.object, sculpt.object)
        bpy.ops.object.bake(
            type="NORMAL" if color_source is None else "EMIT",
            use_selected_to_active=True,
            cage_extrusion=CAGE_M,
            max_ray_distance=RAY_M,
            margin=12 * SUPERSAMPLING,
        )
        with tempfile.TemporaryDirectory() as folder:
            baked[role].image = _averaged_jpeg(image, texture_size, folder)
        bpy.data.images.remove(image)
    return baked


def _split_materials(game_mesh, baked_material, materials):
    """One material per kind of surface, all with the baked textures, so that each can have its own detail."""
    mesh = game_mesh.object.data
    mesh.materials.clear()
    for material in materials:
        named = baked_material.copy()
        named.name = material.name
        mesh.materials.append(named)
    mesh.polygons.foreach_set("material_index", game_mesh.material_of_triangle.astype(np.int32))
    mesh.update()


def save_baked_model(sculpt, game_mesh, graph, surface, materials, texture_size, path):
    material = bpy.data.materials.new("baked")
    material.use_nodes = True
    material.use_backface_culling = True  # the .glb is then not double-sided
    game_mesh.object.data.materials.append(material)
    game_mesh.object.active_material = material
    baked = _bake_images(sculpt, game_mesh, graph, surface, texture_size)

    nodes, links = material.node_tree.nodes, material.node_tree.links
    shader = next(node for node in nodes if node.type == "BSDF_PRINCIPLED")
    links.new(baked["color"].outputs[0], shader.inputs["Base Color"])
    normal_map = nodes.new("ShaderNodeNormalMap")
    links.new(baked["normal"].outputs[0], normal_map.inputs["Color"])
    links.new(normal_map.outputs[0], shader.inputs["Normal"])
    channels = nodes.new("ShaderNodeSeparateColor")
    links.new(baked["orm"].outputs[0], channels.inputs[0])
    links.new(channels.outputs[1], shader.inputs["Roughness"])
    links.new(channels.outputs[2], shader.inputs["Metallic"])
    # The group's name is how Blender's exporter finds the occlusion.
    group = bpy.data.node_groups.new("glTF Material Output", "ShaderNodeTree")
    group.interface.new_socket("Occlusion", in_out="INPUT", socket_type="NodeSocketFloat")
    gltf_output = nodes.new("ShaderNodeGroup")
    gltf_output.node_tree = group
    links.new(channels.outputs[0], gltf_output.inputs[0])

    _split_materials(game_mesh, material, materials)
    path.parent.mkdir(parents=True, exist_ok=True)
    shapes.select(game_mesh.object)
    bpy.ops.export_scene.gltf(
        filepath=str(path),
        use_selection=True,
        export_tangents=True,
        export_image_format="AUTO",  # the JPEGs as they are
    )
