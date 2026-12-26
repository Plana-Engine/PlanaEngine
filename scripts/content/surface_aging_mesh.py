"""Shapes for bake_surface_aging.py: reads .glb meshes, draws their height map and lays them out on it."""

import json
import struct

import numpy as np

COMPONENT_TYPES = {5123: np.uint16, 5125: np.uint32, 5126: np.float32}
COMPONENTS_PER_TYPE = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}
# The axes of a chart in model space: right, up in the picture, toward the viewer.
CHART_AXES = {"front": np.array([[1, 0, 0], [0, 1, 0], [0, 0, 1]]), "top": np.array([[1, 0, 0], [0, 0, -1], [0, 1, 0]])}
POINTS_PER_CHUNK = 8_000_000
NOT_BAKED = -1.0
PIECE_SEED = 3


class GlbMesh:
    """The first primitive of a .glb file."""

    def __init__(self, path):
        self.path = path
        self.data = bytearray(path.read_bytes())
        json_length = struct.unpack_from("<I", self.data, 12)[0]
        self.document = json.loads(self.data[20 : 20 + json_length])
        self.binary_start = 28 + json_length
        primitive = self.document["meshes"][0]["primitives"][0]
        self.attributes = primitive["attributes"]
        if "TEXCOORD_1" not in self.attributes:
            raise ValueError(f"{path} needs a second UV set; export it with one, whatever it holds")
        self.positions = self.accessor(self.attributes["POSITION"])
        self.normals = self.accessor(self.attributes["NORMAL"])
        self.triangles = self.accessor(primitive["indices"]).reshape(-1, 3).astype(np.int64)

    def accessor(self, index):
        accessor = self.document["accessors"][index]
        view = self.document["bufferViews"][accessor["bufferView"]]
        columns = COMPONENTS_PER_TYPE[accessor["type"]]
        kind = np.dtype(COMPONENT_TYPES[accessor["componentType"]])
        if view.get("byteStride", kind.itemsize * columns) != kind.itemsize * columns:
            raise ValueError(f"{self.path} interleaves its vertices, which is not supported")
        start = self.binary_start + view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
        return np.frombuffer(self.data, kind, accessor["count"] * columns, start).reshape(-1, columns).copy()

    def write_second_uv(self, coordinates):
        self.write_accessor("TEXCOORD_1", coordinates.astype("<f4"))

    def write_colors(self, colors):
        """Red, green and blue of every vertex, 0 to 1; the alpha stays."""
        written = self.accessor(self.attributes["COLOR_0"])
        written[:, :3] = np.round(colors * np.iinfo(written.dtype).max)
        self.write_accessor("COLOR_0", written)

    def write_accessor(self, attribute, values):
        accessor = self.document["accessors"][self.attributes[attribute]]
        view = self.document["bufferViews"][accessor["bufferView"]]
        start = self.binary_start + view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
        packed = values.tobytes()
        self.data[start : start + len(packed)] = packed
        self.path.write_bytes(self.data)


def component_labels(mesh):
    """One number per vertex, the same for all vertices that triangles or a shared place connect."""
    places = np.unique(np.round(mesh.positions / 1e-4).astype(np.int64), axis=0, return_inverse=True)[1].reshape(-1)
    triangles = places[mesh.triangles]
    labels = np.arange(places.max() + 1)
    while True:
        lowest = labels[triangles].min(axis=1)
        updated = labels.copy()
        for corner in range(3):
            np.minimum.at(updated, triangles[:, corner], lowest)
        updated = updated[updated]
        if np.array_equal(updated, labels):
            return labels[places]
        labels = updated


def piece_tones(labels, spread):
    """A color for each vertex, the same over a whole piece: boards differ in lightness and a little in hue."""
    random = np.random.default_rng(PIECE_SEED)
    count = labels.max() + 1
    light = 1.0 - spread * random.random(count)
    warm = 0.25 * spread * (random.random(count) - 0.5)
    return np.clip(light[:, None] * (1.0 + warm[:, None] * np.array([1.0, 0.0, -1.0])), 0.0, 1.0)[labels]


def vertices_in_chart(chart, mesh, labels):
    """Whole pieces only: a piece is in a chart if it does not reach out of the chart's box."""
    local = mesh.positions @ CHART_AXES[chart["view"]].T
    ranges = np.array([chart["right"], chart["up"], chart["depth"]])
    tolerance = np.array([0.02, 0.5, 0.0])
    outside = ((local < ranges[:, 0] - tolerance) | (local > ranges[:, 1] + tolerance)).any(axis=1)
    has_outside = np.zeros(labels.max() + 1, bool)
    has_outside[labels[outside]] = True
    return ~has_outside[labels]


def texel_positions(chart, local, width, height):
    column = (local[:, 0] - chart["right"][0]) / (chart["right"][1] - chart["right"][0]) * width
    row = (chart["up"][1] - local[:, 1]) / (chart["up"][1] - chart["up"][0]) * height
    return np.stack([column, row], axis=1)


def height_map(chart, labelled_meshes, width, height):
    """Metres toward the viewer per texel, and the number of the mesh that is seen there (-1 for none)."""
    nearest = np.full(width * height, -np.inf, np.float32)
    owners = np.full(width * height, -1, np.int16)
    for number, (mesh, labels) in enumerate(labelled_meshes):
        before = nearest.copy()
        inside = vertices_in_chart(chart, mesh, labels)
        local = mesh.positions @ CHART_AXES[chart["view"]].T
        places = np.column_stack([texel_positions(chart, local, width, height), local[:, 2]]).astype(np.float32)
        corners = places[mesh.triangles[inside[mesh.triangles[:, 0]]]]
        draw_heights(corners, nearest, width, height)
        owners[nearest > before] = number
    return nearest.reshape(height, width), owners.reshape(height, width)


def draw_heights(corners, nearest, width, height):
    """Covers each triangle with points half a texel apart."""
    edges = np.linalg.norm((np.roll(corners, -1, axis=1) - corners)[..., :2], axis=2)
    longest = edges.argmax(axis=1)
    order = (longest[:, None] + np.arange(3)) % 3
    corners = np.take_along_axis(corners, order[..., None], axis=1)
    along = np.ceil(2.0 * edges.max(axis=1)).astype(np.int64) + 2
    base = corners[:, 1, :2] - corners[:, 0, :2]
    side = corners[:, 2, :2] - corners[:, 0, :2]
    area = np.abs(base[:, 0] * side[:, 1] - base[:, 1] * side[:, 0])
    across = np.ceil(2.0 * area / np.maximum(edges.max(axis=1), 1e-6)).astype(np.int64) + 2
    counts = along * across
    chunks = np.cumsum(counts) // POINTS_PER_CHUNK
    for chunk in np.unique(chunks):
        members = np.flatnonzero(chunks == chunk)
        triangle = np.repeat(members, counts[members])
        starts = np.cumsum(counts[members]) - counts[members]
        point = np.arange(len(triangle)) - np.repeat(starts, counts[members])
        s = ((point % along[triangle]) / (along[triangle] - 1)).astype(np.float32)[:, None]
        t = ((point // along[triangle]) / (across[triangle] - 1)).astype(np.float32)[:, None]
        first, second, third = (corners[triangle, corner] for corner in range(3))
        places = (first * (1 - s) + second * s) * (1 - t) + third * t
        column = np.floor(places[:, 0]).astype(np.int64)
        row = np.floor(places[:, 1]).astype(np.int64)
        kept = (column >= 0) & (column < width) & (row >= 0) & (row < height)
        np.maximum.at(nearest, row[kept] * width + column[kept], places[kept, 2])


def chart_coordinates(mesh, labels, placed_charts, texture_height):
    """The second UV of every vertex. Sides are unfolded onto the face in front of them, so nothing is stretched."""
    coordinates = np.full((len(mesh.positions), 2), NOT_BAKED, np.float32)
    for chart, heights, first_row in reversed(placed_charts):
        height, width = heights.shape
        inside = vertices_in_chart(chart, mesh, labels)
        axes = CHART_AXES[chart["view"]]
        local = mesh.positions[inside] @ axes.T
        normals = mesh.normals[inside] @ axes.T
        texels_per_metre = width / (chart["right"][1] - chart["right"][0])
        texels = texel_positions(chart, local, width, height)
        inward = np.stack([-normals[:, 0], normals[:, 1]], axis=1)
        sideways = np.linalg.norm(inward, axis=1, keepdims=True)
        inward = np.where(sideways > 0.5, inward / np.maximum(sideways, 1e-6), 0.0)
        beside = np.clip((texels + 1.5 * inward).astype(np.int64), 0, [width - 1, height - 1])
        front = heights[beside[:, 1], beside[:, 0]]
        behind = np.clip(np.where(np.isfinite(front), front - local[:, 2], 0.0), 0.0, 0.5)
        texels = np.clip(texels + inward * behind[:, None] * texels_per_metre, 1.0, [width - 1.0, height - 1.0])
        coordinates[inside] = (texels + [0, first_row]) / [width, texture_height]
    return coordinates
