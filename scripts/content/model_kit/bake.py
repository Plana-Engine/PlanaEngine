# SPDX-License-Identifier: GPL-3.0-or-later
"""The mesh the game draws, with the sculpt's surface baked into its color, normal and occlusion-roughness-metallic
textures, saved as one .glb."""

import pathlib
import tempfile
from dataclasses import dataclass

import bpy
import numpy as np
from PIL import Image

from . import shapes

FRONT, BACK, LOWER_END, UPPER_END = range(4)
RIM_M = 0.0015  # how far below the outer face the side of a part begins
GAP_M = 0.01  # between two UV islands before they are packed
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


def _simplify(points, quads, triangle_count):
    mesh = bpy.data.meshes.new("part")
    mesh.from_pydata(points.tolist(), [], quads.tolist())
    part = shapes.add_object(mesh)
    shapes.apply_modifier(part, "DECIMATE", ratio=min(1.0, triangle_count / (2 * len(quads))))
    shapes.apply_modifier(part, "TRIANGULATE")
    simple = shapes.read_points(part.data), shapes.read_faces(part.data, 3)
    shapes.remove(part)
    return simple


def _lay_out_uvs(part, points, triangles):
    """UVs in meters straight from the places on the part, so nothing can fold or stretch, and the island each triangle
    is in. The sides of a part unfold next to its front."""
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
    return np.stack([u, v], axis=-1), side * 16 + piece


def _pack(uvs, islands):
    """Sets the islands side by side; Blender then packs them, turning them if that helps."""
    names, island_of = np.unique(islands, return_inverse=True)
    right = 0.0
    for index in range(len(names)):
        inside = island_of == index
        low, high = uvs[inside].min(axis=(0, 1)), uvs[inside].max(axis=(0, 1))
        uvs[inside] += (right - low[0], -low[1])
        right += high[0] - low[0] + GAP_M
    return uvs / right


def _check_uvs(points, triangles, uvs, texture_size):
    """Texels per mm of the whole model. A part with far fewer would show as a blurred or smeared patch."""
    first, second = uvs[:, 1] - uvs[:, 0], uvs[:, 2] - uvs[:, 0]
    uv_areas = np.abs(first[:, 0] * second[:, 1] - first[:, 1] * second[:, 0]) / 2
    corners = points[triangles]
    areas = np.linalg.norm(np.cross(corners[:, 1] - corners[:, 0], corners[:, 2] - corners[:, 0]), axis=1) / 2
    average = uv_areas.sum() / areas.sum()
    stretched = areas[uv_areas < areas * average * MIN_DENSITY**2].sum() / areas.sum()
    if stretched > MAX_STRETCHED_SHARE:
        raise ValueError(f"{stretched:.0%} of the surface has stretched UVs: check the lay_out of the parts")
    return average**0.5 * texture_size / 1000


def make_game_mesh(sculpt, name, texture_size):
    all_points, all_triangles, all_uvs, all_islands = [], [], [], []
    point_count = 0
    for index, part in enumerate(sculpt.parts):
        begin, end = sculpt.point_ranges[index]
        points, triangles = _simplify(sculpt.points[begin:end], sculpt.part_faces[index], part.triangle_count)
        uvs, islands = _lay_out_uvs(part, points, triangles)
        all_points.append(points)
        all_triangles.append(triangles + point_count)
        all_uvs.append(uvs)
        all_islands.append(islands + index * 64)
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
    bpy.ops.uv.pack_islands(rotate=True, rotate_method="CARDINAL", scale=True, margin=0.0012, shape_method="AABB")
    bpy.ops.object.mode_set(mode="OBJECT")

    packed = np.empty(len(mesh.loops) * 2, np.float32)
    mesh.uv_layers.active.data.foreach_get("uv", packed)
    texels_per_mm = _check_uvs(points, triangles, packed.reshape(-1, 3, 2), texture_size)
    return GameMesh(game_object, len(triangles), texels_per_mm)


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
    for role, color_source, sample_count in (
        ("normal", None, 4),
        ("color", surface.color.socket, 4),
        ("orm", packed.outputs[0], 2),
    ):
        image = bpy.data.images.new(role, texture_size * SUPERSAMPLING, texture_size * SUPERSAMPLING)
        image.colorspace_settings.name = "sRGB" if role == "color" else "Non-Color"
        baked[role] = nodes.new("ShaderNodeTexImage")
        baked[role].image = image
        nodes.active = baked[role]
        if color_source is not None:
            graph.tree.links.new(color_source, emission.inputs[0])
        shown = diffuse if color_source is None else emission
        graph.tree.links.new(shown.outputs[0], output.inputs[0])
        bpy.context.scene.cycles.samples = sample_count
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


def save_baked_model(sculpt, game_mesh, graph, surface, texture_size, path):
    material = bpy.data.materials.new(game_mesh.object.name)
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

    path.parent.mkdir(parents=True, exist_ok=True)
    shapes.select(game_mesh.object)
    bpy.ops.export_scene.gltf(
        filepath=str(path),
        use_selection=True,
        export_tangents=True,
        export_image_format="AUTO",  # the JPEGs as they are
    )
