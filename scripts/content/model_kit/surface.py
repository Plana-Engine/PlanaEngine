# SPDX-License-Identifier: GPL-3.0-or-later
"""The surface of the sculpt as a Blender node graph, written like arithmetic: `mix(wood, rust, mask * 0.8)`."""

from dataclasses import dataclass

import bpy
import numpy as np
from cc0_assets import POLY_HAVEN_FILES

from .fields import normalized_height


@dataclass(frozen=True)
class Scan:
    """Color and height of a Poly Haven texture (CC0) that covers `size_m` meters. Without a height, the brightness of
    the color stands in for it: the pores and cracks of wood are dark."""

    asset: str
    resolution: str
    size_m: float
    color_sha256: str
    height_sha256: str | None = None
    color_channel: str = "diff"

    def _file_name(self, channel):
        return f"{self.asset}_{channel}_{self.resolution}.png"

    def downloads(self):
        base = f"{POLY_HAVEN_FILES}/Textures/png/{self.resolution}/{self.asset}"
        files = [(self._file_name(self.color_channel), self.color_sha256)]
        if self.height_sha256 is not None:
            files.append((self._file_name("disp"), self.height_sha256))
        return [(name, f"{base}/{name}", sha256) for name, sha256 in files]


class ScanImages:
    """The downloaded files of a Scan."""

    def __init__(self, scan, folder):
        self.name = scan.asset
        self.size_m = scan.size_m
        files = [folder / name for name, _, _ in scan.downloads()]
        self.color = bpy.data.images.load(str(files[0]))
        self.height = bpy.data.images.load(str(files[-1]))
        self.height.colorspace_settings.name = "Non-Color"

    @staticmethod
    def _read(image):
        width, rows = image.size
        rgba = np.empty(width * rows * 4, np.float32)
        image.pixels.foreach_get(rgba)
        return rgba.reshape(rows, width, 4)

    def height_map(self):
        return normalized_height(self._read(self.height)[:, :, 0], self.size_m)

    def brightness(self):
        """Of the color, in linear light."""
        return self._read(self.color)[:, :, :3] ** 2.2 @ np.array([0.2126, 0.7152, 0.0722], np.float32)


class Value:
    """An output of the graph: a color, or a number that + - * take."""

    def __init__(self, graph, socket):
        self.graph = graph
        self.socket = socket

    def __mul__(self, other):
        return self.graph.arithmetic("MULTIPLY", self, other)

    def __add__(self, other):
        return self.graph.arithmetic("ADD", self, other)

    def __sub__(self, other):
        return self.graph.arithmetic("SUBTRACT", self, other)

    def __rsub__(self, other):
        return self.graph.arithmetic("SUBTRACT", other, self)

    def remap(self, start, end):
        """0 at `start`, 1 at `end`, clamped."""
        node = self.graph.add_node("ShaderNodeMapRange")
        node.inputs["From Min"].default_value = start
        node.inputs["From Max"].default_value = end
        self.graph.connect(self, node.inputs["Value"])
        return Value(self.graph, node.outputs["Result"])

    def adjust(self, saturation=1.0, brightness=1.0, hue=0.5):
        node = self.graph.add_node("ShaderNodeHueSaturation")
        node.inputs["Hue"].default_value = hue
        node.inputs["Saturation"].default_value = saturation
        node.inputs["Value"].default_value = brightness
        self.graph.connect(self, node.inputs["Color"])
        return Value(self.graph, node.outputs["Color"])


@dataclass(frozen=True)
class Surface:
    color: Value
    normal: Value
    occlusion: Value
    roughness: Value
    metallic: Value


class SurfaceGraph:
    def __init__(self, sculpt):
        self.mask_places = sculpt.mask_places
        self.material = bpy.data.materials.new("sculpt")
        self.material.use_nodes = True
        self.tree = self.material.node_tree
        self.tree.nodes.clear()
        sculpt.mesh.materials.append(self.material)
        self.place = self.add_node("ShaderNodeAttribute", attribute_name="place").outputs["Vector"]
        self.painted = {}
        self.projection = self._painted_channels("projection")

    def add_node(self, kind, **settings):
        node = self.tree.nodes.new(kind)
        for name, value in settings.items():
            setattr(node, name, value)
        return node

    def connect(self, value, node_input):
        """A constant (a number, or RGBA for a color) or the output of another node."""
        if isinstance(value, Value):
            self.tree.links.new(value.socket, node_input)
        else:
            node_input.default_value = value

    def arithmetic(self, operation, left, right):
        node = self.add_node("ShaderNodeMath", operation=operation)
        self.connect(left, node.inputs[0])
        self.connect(right, node.inputs[1])
        return Value(self, node.outputs[0])

    def _painted_channels(self, attribute_name):
        if attribute_name not in self.painted:
            attribute = self.add_node("ShaderNodeVertexColor", layer_name=attribute_name)
            separate = self.add_node("ShaderNodeSeparateColor")
            self.tree.links.new(attribute.outputs["Color"], separate.inputs[0])
            self.painted[attribute_name] = [Value(self, output) for output in separate.outputs]
        return self.painted[attribute_name]

    def mask(self, name):
        attribute_name, channel = self.mask_places[name]
        return self._painted_channels(attribute_name)[channel]

    def mix(self, base, top, amount, blend="MIX"):
        node = self.add_node("ShaderNodeMix", data_type="RGBA", blend_type=blend)
        self.connect(amount, node.inputs[0])
        self.connect(base, node.inputs[6])
        self.connect(top, node.inputs[7])
        return Value(self, node.outputs[2])

    def noise(self, per_meter, detail=3.0, stretch=(1.0, 1.0, 1.0)):
        scaled = self.add_node("ShaderNodeVectorMath", operation="MULTIPLY")
        self.tree.links.new(self.place, scaled.inputs[0])
        scaled.inputs[1].default_value = stretch
        node = self.add_node("ShaderNodeTexNoise")
        node.inputs["Scale"].default_value = per_meter
        node.inputs["Detail"].default_value = detail
        self.tree.links.new(scaled.outputs[0], node.inputs["Vector"])
        return Value(self, node.outputs[0])

    def scan(self, image, size_m):
        """An image laid on every part along the part's own axes, blended between the sides it looks to."""
        axes = self.add_node("ShaderNodeSeparateXYZ")
        self.tree.links.new(self.place, axes.inputs[0])
        across, along, out = (Value(self, output) * (1.0 / size_m) for output in axes.outputs)
        total = None
        for weight, (u, v) in zip(self.projection, ((out, along), (across, out), (across, along)), strict=False):
            combined = self.add_node("ShaderNodeCombineXYZ")
            self.connect(u, combined.inputs[0])
            self.connect(v, combined.inputs[1])
            texture = self.add_node("ShaderNodeTexImage", image=image)
            self.tree.links.new(combined.outputs[0], texture.inputs[0])
            weighted = self.add_node("ShaderNodeVectorMath", operation="SCALE")
            self.tree.links.new(texture.outputs[0], weighted.inputs[0])
            self.connect(weight, weighted.inputs["Scale"])
            if total is None:
                total = weighted
            else:
                added = self.add_node("ShaderNodeVectorMath", operation="ADD")
                self.tree.links.new(total.outputs[0], added.inputs[0])
                self.tree.links.new(weighted.outputs[0], added.inputs[1])
                total = added
        return Value(self, total.outputs[0])

    def bump(self, height, depth_m, strength, below=None):
        """Detail finer than the sculpt, as a normal; `below` is the normal it lies on."""
        node = self.add_node("ShaderNodeBump")
        node.inputs["Distance"].default_value = depth_m
        self.connect(height, node.inputs["Height"])
        self.connect(strength, node.inputs["Strength"])
        if below is not None:
            self.connect(below, node.inputs["Normal"])
        return Value(self, node.outputs[0])

    def gray(self, color):
        separate = self.add_node("ShaderNodeSeparateColor")
        self.connect(color, separate.inputs[0])
        return Value(self, separate.outputs[0])
