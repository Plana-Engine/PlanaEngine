# SPDX-License-Identifier: GPL-3.0-or-later
"""An old hand winch, 0.65 m tall with its crank: two cast frames on timbers, a drum with a laid rope and a hook, a spur
gear of 60 teeth that a pinion of 14 drives, a ratchet with its pawl, and a crank with a wooden grip.

Built after photos of old cast iron gear trains: teeth worn to bare dark steel with grease between them, spokes that
flow into rim and hub, a rim around every casting, and paint that flakes off to rust from the edges.

X runs along the shafts, -Y is the front; the rope comes off the drum and hangs on the hook at the back. Outlines
lie in (y, z)."""

import math

import numpy as np
from model_kit import shapes
from model_kit.fields import noise, smooth_step
from model_kit.sculpt import Material, Part, Sculpt
from model_kit.shapes import circle, combine, extruded, gear_outline, rod, rounded_box, tube, turned
from model_kit.surface import Scan, Surface, SurfaceGraph
from scipy.spatial import cKDTree

GAME = "showcase"
TEXTURE_SIZE = 2048
SCANS = {
    "rust": Scan(
        "rust_coarse_01",
        "2k",
        1.1,
        "850d973617b37316139dd4dbbfacedff7e4c79a55523d1e8665079f4385595c5",
        "1b6c114ee36c89bf9cf86f4e55028346c59e5e6a0e8b0351c3a5b788278ac393",
    ),
    "wood": Scan(
        "fine_grained_wood",
        "4k",
        0.6,
        "0835fce342e50530b8b956fdebeac806b02d50b0cbe3bcd562ee0abe66750673",
        color_channel="col",
    ),
    "paint": Scan("green_metal_rust", "2k", 1.0, "c9172ec45f10bca0a9c23b5f1bf462c4a85d314e1230b948bb6b96ada08e897c"),
}
MATERIALS = (
    Material("Painted", "rust", 0.07),
    Material("Rusty", "rust", 0.45),
    Material("Wood", "wood", 0.9, 0.005),
    Material("Rope", "wood", 0.8, 0.005),
)
PAINTED, RUSTY, WOOD, ROPE = range(4)
PAINTED_PARTS = ("left frame", "right frame", "drum", "gear", "pinion", "ratchet", "pawl")

FRAME_X = 0.17  # of the middle of each frame
FRAME_THICKNESS = 0.014
RIM_WIDTH, RIM_THICKNESS = 0.010, 0.026
FOOT_TOP = 0.090
TIMBER_HEIGHT = 0.075
DRUM_AXIS = (0.0, 0.270)
CRANK_AXIS = (0.060, 0.445)  # as far from the drum's axis as both pitch radii together
MODULE = 0.005
GEAR_TEETH, PINION_TEETH = 60, 14
GEAR_X, GEAR_WIDTH = 0.213, 0.032
PINION_WIDTH = 0.040
DRUM_SHAFT, CRANK_SHAFT = 0.016, 0.013
RATCHET_X, RATCHET_RADIUS = -0.198, 0.075
PAWL_PIN = (-0.012, 0.402)
TIE_RODS = ((-0.150, 0.118), (0.150, 0.118), (-0.022, 0.470))
CRANK_TURN = math.radians(28.0)
CRANK_LENGTH = 0.270
CRANK_X = 0.269
ROPE_RADIUS = 0.006
ROPE_LAY = 0.040  # one turn of its three strands
ROPE_PITCH = 0.0127
INNER_COIL, OUTER_COIL = 0.0558, 0.0664
ROPE_START, ROPE_TURNS, OUTER_TURNS = -0.1215, 18.9, 10.35


def upright(points):
    """Places as (x, height, toward the back), the same for every part that stands straight."""
    axes = np.zeros((len(points), 3, 3))
    axes[:, 0, 0] = axes[:, 1, 2] = 1.0
    axes[:, 2, 1] = -1.0
    return np.stack([points[:, 0], points[:, 2], -points[:, 1]], axis=1), axes


def iron_part(name, size_m, solid, point_distance_m, triangle_count, texel_density=1.0):
    return Part(
        name,
        size_m,
        solid,
        PAINTED if name in PAINTED_PARTS else RUSTY,
        upright,
        point_distance_m,
        triangle_count,
        texel_density=texel_density,
        has_many_sides=True,
    )


def rounded_corners(corners, radius):
    """The same corners, with every side straight but for `radius` at each end, or less where the side is short."""
    corners = np.asarray(corners, np.float64)
    points = []
    for index, corner in enumerate(corners):
        before, after = corners[index - 1] - corner, corners[(index + 1) % len(corners)] - corner
        before_length, after_length = np.linalg.norm(before), np.linalg.norm(after)
        reach = min(radius, 0.49 * before_length, 0.49 * after_length)
        start = corner + before / before_length * reach
        end = corner + after / after_length * reach
        for t in np.linspace(0.0, 1.0, 9):
            points.append((1 - t) ** 2 * start + 2 * t * (1 - t) * corner + t**2 * end)
    return np.array(points)


def moved_in(outline, distance):
    """The outline of a counterclockwise shape, moved toward its inside."""
    sides = np.roll(outline, -1, axis=0) - np.roll(outline, 1, axis=0)
    normals = np.stack([-sides[:, 1], sides[:, 0]], axis=1) / np.linalg.norm(sides, axis=1, keepdims=True)
    return outline + normals * distance


def cut_bore(solid, axis, radius):
    combine(solid, extruded(circle(axis, radius), -0.5, 0.5), "DIFFERENCE")


def around(middle, width):
    return middle - width / 2.0, middle + width / 2.0


FRAME_OUTLINE = rounded_corners(
    [
        (0.198, 0.076),
        (0.190, 0.120),
        (0.112, 0.235),
        (0.098, 0.330),
        (0.122, 0.430),
        (0.104, 0.500),
        (0.040, 0.522),
        (-0.030, 0.508),
        (-0.060, 0.450),
        (-0.062, 0.350),
        (-0.106, 0.240),
        (-0.190, 0.120),
        (-0.198, 0.076),
    ],
    0.040,
)
FRAME_WINDOW = rounded_corners([(0.112, 0.118), (0.066, 0.200), (-0.066, 0.200), (-0.112, 0.118)], 0.018)


def make_frame(side):
    middle = side * FRAME_X
    name = "right" if side > 0 else "left"
    plate = extruded(FRAME_OUTLINE, *around(middle, FRAME_THICKNESS))
    rim = extruded(FRAME_OUTLINE, *around(middle, RIM_THICKNESS))
    combine(rim, extruded(moved_in(FRAME_OUTLINE, RIM_WIDTH), -0.5, 0.5), "DIFFERENCE")
    window_rim = extruded(moved_in(FRAME_WINDOW, -RIM_WIDTH), *around(middle, RIM_THICKNESS))
    foot = rounded_box((middle, 0.0, (TIMBER_HEIGHT + FOOT_TOP) / 2.0), (0.096, 0.404, FOOT_TOP - TIMBER_HEIGHT), 0.003)
    for more in (rim, window_rim, foot):
        combine(plate, more, "UNION")
    combine(plate, extruded(FRAME_WINDOW, -0.5, 0.5), "DIFFERENCE")
    for axis, radius, shaft in ((DRUM_AXIS, 0.034, DRUM_SHAFT), (CRANK_AXIS, 0.030, CRANK_SHAFT)):
        start, end = around(middle, 0.036)
        boss = turned(
            axis, ((start, radius - 0.003), (start + 0.003, radius), (end - 0.003, radius), (end, radius - 0.003))
        )
        combine(plate, boss, "UNION")
        cut_bore(plate, axis, shaft + 0.0004)
    height = float(FRAME_OUTLINE[:, 1].max()) - TIMBER_HEIGHT
    return iron_part(f"{name} frame", (0.096, height, 0.404), plate, 0.0013, 6600)


def make_gear():
    first_tooth = math.atan2(CRANK_AXIS[1] - DRUM_AXIS[1], CRANK_AXIS[0] - DRUM_AXIS[0])
    start, end = around(GEAR_X, GEAR_WIDTH)
    gear = extruded(gear_outline(DRUM_AXIS, MODULE, GEAR_TEETH, first_tooth), start, end)
    for low, high in ((start - 0.01, start + 0.008), (end - 0.008, end + 0.01)):
        recess = extruded(circle(DRUM_AXIS, 0.127, 128), low, high)
        combine(recess, extruded(circle(DRUM_AXIS, 0.035), -0.5, 0.5), "DIFFERENCE")
        combine(gear, recess, "DIFFERENCE")
    for spoke in range(6):
        turn = spoke * math.pi / 3.0 + 0.3
        corners = []
        for radius, half_spoke in ((0.046, 0.0125), (0.119, 0.0095)):
            half_gap = math.pi / 6.0 - half_spoke / radius
            steps = np.linspace(-half_gap, half_gap, 5 if radius > 0.1 else 2)
            corners.append([(radius * math.cos(turn + a), radius * math.sin(turn + a)) for a in steps])
        window = np.array(corners[1] + corners[0][::-1]) + DRUM_AXIS
        combine(gear, extruded(rounded_corners(window, 0.0065), -0.5, 0.5), "DIFFERENCE")
    combine(gear, turned(DRUM_AXIS, ((0.190, 0.031), (0.193, 0.034), (0.233, 0.034), (0.236, 0.031))), "UNION")
    cut_bore(gear, DRUM_AXIS, DRUM_SHAFT + 0.0004)
    across = MODULE * (GEAR_TEETH + 2)
    return iron_part("gear", (0.046, across, across), gear, 0.0008, 13000, 1.4)


def make_pinion():
    toward_gear = math.atan2(DRUM_AXIS[1] - CRANK_AXIS[1], DRUM_AXIS[0] - CRANK_AXIS[0])
    outline = gear_outline(CRANK_AXIS, MODULE, PINION_TEETH, toward_gear + math.pi / PINION_TEETH)
    pinion = extruded(outline, *around(GEAR_X, PINION_WIDTH))
    combine(pinion, turned(CRANK_AXIS, ((0.230, 0.022), (0.246, 0.022), (0.248, 0.020))), "UNION")
    cut_bore(pinion, CRANK_AXIS, CRANK_SHAFT + 0.0004)
    across = MODULE * (PINION_TEETH + 2)
    return iron_part("pinion", (0.055, across, across), pinion, 0.0007, 3000, 1.5)


def make_ratchet():
    outline = []
    for tooth in range(18):
        angle, step = tooth * math.pi / 9.0, math.pi / 9.0
        for share, radius in ((0.0, 0.0655), (0.03, 0.0660), (0.90, RATCHET_RADIUS), (0.97, RATCHET_RADIUS - 0.0005)):
            turn = angle + share * step
            outline.append((DRUM_AXIS[0] + radius * math.cos(turn), DRUM_AXIS[1] + radius * math.sin(turn)))
    ratchet = extruded(outline, *around(RATCHET_X, 0.013))
    combine(ratchet, turned(DRUM_AXIS, ((-0.213, 0.025), (-0.211, 0.027), (-0.192, 0.027))), "UNION")
    cut_bore(ratchet, DRUM_AXIS, DRUM_SHAFT + 0.0004)
    return iron_part("ratchet", (0.0215, 0.150, 0.150), ratchet, 0.0008, 1500, 1.2)


def make_pawl():
    """It lies in the notch of a tooth, and its tail is the handle that lifts it."""
    tip = (0.0275, 0.334)
    outline = [
        (tip[0] + 0.004, tip[1] + 0.001),
        (tip[0] + 0.007, tip[1] + 0.012),
        (0.006, 0.410),
        (-0.008, 0.417),
        (-0.052, 0.441),
        (-0.066, 0.441),
        (-0.067, 0.430),
        (-0.028, 0.401),
        (-0.022, 0.388),
        (-0.010, 0.383),
        (tip[0] - 0.005, tip[1] + 0.002),
    ]
    pawl = extruded(rounded_corners(outline, 0.0028), -0.2035, -0.1930)
    cut_bore(pawl, PAWL_PIN, 0.0072)
    low, high = np.min(outline, axis=0), np.max(outline, axis=0)
    return iron_part("pawl", (0.0105, high[1] - low[1], high[0] - low[0]), pawl, 0.0007, 420, 1.3)


def nut(axis, start, end, width, turn, corner_count=6):
    corner = width / 2.0 / math.cos(math.pi / corner_count)
    angles = [turn + index * 2.0 * math.pi / corner_count for index in range(corner_count)]
    solid = extruded([(axis[0] + corner * math.cos(a), axis[1] + corner * math.sin(a)) for a in angles], start, end)
    chamfer = turned(
        axis,
        (
            (start, 0.96 * width / 2),
            (start + 0.1 * width, corner),
            (end - 0.1 * width, corner),
            (end, 0.96 * width / 2),
        ),
    )
    combine(solid, chamfer, "INTERSECT")
    return solid


def bolted(name, axis, start, end, radius, nuts, random):
    """A rod with a washer and a nut at (x, direction) each; the size allows for however far a nut is turned."""
    solid = rod(axis, start, end, radius)
    width = radius * 2.7
    for x, direction in nuts:
        inner, outer = sorted((x, x + direction * 0.0022))
        combine(solid, turned(axis, ((inner, width * 0.66), (outer, width * 0.66))), "UNION")
        inner, outer = sorted((x + direction * 0.002, x + direction * (0.002 + radius * 1.55)))
        combine(solid, nut(axis, inner, outer, width, random.uniform(0.0, 1.0)), "UNION")
    size = 2.0 * (width * 0.66 if nuts else radius)
    return iron_part(name, (end - start, size, size), solid, 0.0007, 500 + 650 * len(nuts), 1.15)


def make_shafts(random):
    drum_shaft = bolted("drum shaft", DRUM_AXIS, -0.222, 0.258, DRUM_SHAFT, (), random)
    crank_shaft = bolted("crank shaft", CRANK_AXIS, -0.206, 0.292, CRANK_SHAFT, ((CRANK_X + 0.0085, 1),), random)
    collar = turned(CRANK_AXIS, ((-0.2035, 0.021), (-0.2015, 0.023), (-0.1905, 0.023), (-0.1885, 0.021)))
    combine(crank_shaft.solid, collar, "UNION")
    combine(drum_shaft.solid, nut(DRUM_AXIS, 0.2365, 0.2495, 0.038, 0.4), "UNION")
    combine(drum_shaft.solid, rod((DRUM_AXIS[0], DRUM_AXIS[1]), -0.2165, -0.2140, 0.024, 0.0004), "UNION")
    drum = iron_part("drum shaft", (0.480, 0.048, 0.048), drum_shaft.solid, 0.0007, 2200, 1.15)
    crank = iron_part("crank shaft", (0.498, 0.0463, 0.0463), crank_shaft.solid, 0.0007, 2400, 1.15)
    ties = []
    outer = FRAME_X + FRAME_THICKNESS / 2.0
    for index, axis in enumerate(TIE_RODS):
        ties.append(bolted(f"tie rod {index}", axis, -0.196, 0.196, 0.0085, ((outer, 1), (-outer, -1)), random))
    pin = bolted("pawl pin", PAWL_PIN, -0.217, -0.170, 0.0070, ((-0.2037, -1),), random)
    return [drum, crank, *ties, pin]


def make_anchor_bolts(random):
    bolts = []
    for side in (-1.0, 1.0):
        for y in (-0.172, 0.172):
            for out in (-0.031, 0.031):
                x, turn = side * FRAME_X + out, random.uniform(-0.5, 0.5)
                corners = [
                    (
                        0.0100 * math.sqrt(2) * math.cos(turn + k * math.pi / 2 + 0.785),
                        0.0100 * math.sqrt(2) * math.sin(turn + k * math.pi / 2 + 0.785),
                    )
                    for k in range(4)
                ]
                head = extruded(
                    [(x + a, y + b) for a, b in rounded_corners(corners, 0.002)],
                    FOOT_TOP + 0.002,
                    FOOT_TOP + 0.0125,
                    "Z",
                )
                combine(head, extruded(circle((x, y), 0.0165, 40), FOOT_TOP - 0.0005, FOOT_TOP + 0.0025, "Z"), "UNION")
                name = f"anchor bolt {len(bolts)}"
                bolts.append(iron_part(name, (0.033, 0.013, 0.033), head, 0.0007, 260, 1.2))
    return bolts


def make_drum():
    end = 0.142
    profile = [(-end, 0.112), (-end + 0.002, 0.114), (-0.134, 0.114), (-0.132, 0.112), (-0.131, 0.053), (-0.128, 0.050)]
    drum = turned(DRUM_AXIS, profile + [(-x, radius) for x, radius in reversed(profile)], 128)
    cut_bore(drum, DRUM_AXIS, DRUM_SHAFT + 0.0004)
    return iron_part("drum", (0.284, 0.228, 0.228), drum, 0.0014, 3000)


def rope_path():
    """Two layers of coils on the drum, then down to the hook. The coils lie a little uneven, as a person winds them."""
    points = []
    for turn in np.arange(0.0, ROPE_TURNS, 1.0 / 48.0):
        angle = -2.0 * math.pi * turn + math.pi
        points.append((ROPE_START + turn * ROPE_PITCH, INNER_COIL * math.cos(angle), INNER_COIL * math.sin(angle)))
    last_x, last_turn = points[-1][0], ROPE_TURNS
    for turn in np.arange(1.0 / 48.0, OUTER_TURNS, 1.0 / 48.0):
        angle = -2.0 * math.pi * (last_turn + turn) + math.pi
        climb = min(1.0, turn / 0.35)
        radius = INNER_COIL + (OUTER_COIL - INNER_COIL) * climb * climb * (3 - 2 * climb)
        x = last_x - max(0.0, turn - 0.2) * ROPE_PITCH * 1.02
        points.append((x + 0.0009 * math.sin(turn * 2.3), radius * math.cos(angle), radius * math.sin(angle)))
    coils = np.array(points) + (0.0, *DRUM_AXIS)
    # It leaves the drum at the front, on its way down.
    front = len(coils) - 1
    while not (coils[front, 1] > OUTER_COIL * 0.985 and abs(coils[front, 2] - DRUM_AXIS[1]) < 0.012):
        front -= 1
    coils = coils[: front + 1]
    start, end = coils[-1], np.array((coils[-1, 0] + 0.004, HOOK_EYE[0], HOOK_EYE[1] + 0.008))
    first_bend, second_bend = start - (0.0, -0.004, 0.055), end + (0.0, -0.012, 0.050)
    t = np.linspace(0.0, 1.0, 40)[1:, None]
    tail = (1 - t) ** 3 * start + 3 * t * (1 - t) ** 2 * first_bend + 3 * t**2 * (1 - t) * second_bend + t**3 * end
    return np.concatenate([coils, tail])


HOOK_EYE = (0.146, 0.176)


class Rope:
    def __init__(self):
        self.path = rope_path()
        steps = np.linalg.norm(np.diff(self.path, axis=0), axis=1)
        self.lengths = np.r_[0.0, np.cumsum(steps)]
        self.tangents = np.gradient(self.path, axis=0)
        self.tangents /= np.linalg.norm(self.tangents, axis=1, keepdims=True)

    def lay_out(self, points):
        """Across goes around the rope, along follows it."""
        _, nearest = cKDTree(self.path).query(points)
        center, along = self.path[nearest], self.tangents[nearest]
        away = points - center
        step = np.einsum("ij,ij->i", away, along)
        away -= along * step[:, None]
        distance = np.linalg.norm(away, axis=1)
        out = away / (distance[:, None] + 1e-12)
        across = np.cross(along, out)
        x_side = np.cross(along, np.cross([1.0, 0.0, 0.0], along))
        x_side /= np.linalg.norm(x_side, axis=1, keepdims=True) + 1e-12
        angle = np.arctan2(np.einsum("ij,ij->i", out, np.cross(along, x_side)), np.einsum("ij,ij->i", out, x_side))
        places = np.stack([angle * ROPE_RADIUS, self.lengths[nearest] + step, distance - ROPE_RADIUS], axis=1)
        return places, np.stack([across, along, out], axis=1)

    def part(self):
        solid = tube(self.path, ROPE_RADIUS, 14)
        length = self.lengths[-1]
        size = (2.0 * math.pi * ROPE_RADIUS, length, 0.0005)

        return Part(
            "rope",
            size,
            solid,
            ROPE,
            self.lay_out,
            0.0007,
            15000,
            self._is_unseen,
            texel_density=1.15,
            has_many_sides=True,
        )

    def _is_unseen(self, places):
        """The inner side of the lower coils lies on the drum."""
        nearest = np.searchsorted(self.lengths, places[:, 1]).clip(0, len(self.path) - 1)
        from_axis = self.path[nearest, 1:] - DRUM_AXIS
        distance = np.hypot(from_axis[:, 0], from_axis[:, 1])
        angle = places[:, 0] / ROPE_RADIUS  # 0 looks along +X, a quarter turn looks to the drum or away from it
        x_side = np.array([1.0, 0.0, 0.0]) - self.tangents[nearest] * self.tangents[nearest, :1]
        up_side = np.cross(self.tangents[nearest], x_side)
        out = np.cos(angle)[:, None] * x_side + np.sin(angle)[:, None] * up_side
        outward = np.einsum("ij,ij->i", out[:, 1:], from_axis) / distance
        return (distance < INNER_COIL + 0.001) & (outward < -0.85)


def make_hook(rope):
    """An eye that the rope is spliced into, and a hook that holds the front tie rod."""
    x = float(rope.path[-1, 0])
    y, z = HOOK_EYE
    rod_y, rod_z = TIE_RODS[1]
    turn = np.linspace(0.0, 2.0 * math.pi, 40, endpoint=False)
    eye_path = [(x, y + 0.0125 * math.sin(a), z - 0.0045 + 0.0125 * math.cos(a)) for a in np.r_[turn, 0.0, turn[1]]]
    hook = tube(eye_path, 0.0045, 14)
    grip = 0.0158  # from the middle of the tie rod to the middle of the hook
    bend = np.radians(np.linspace(75.0, -165.0, 30))
    shank = [(x, y, z - 0.0165), (x, y + 0.002, z - 0.024), (x, y + 0.006, z - 0.031)]
    curve = [(x, rod_y + grip * math.cos(a), rod_z + grip * math.sin(a)) for a in bend]
    path = np.array(shank + curve + [(x, rod_y - grip - 0.003, rod_z + 0.006)])
    thickness = np.interp(np.arange(len(path)), (0, 3, 16, 28, len(path) - 1), (0.0050, 0.0058, 0.0072, 0.0050, 0.0030))
    combine(hook, tube(path, thickness, 14), "UNION")
    sleeve_top = rope.path[-7]
    return hook, x, sleeve_top


def make_crank():
    direction = np.array((math.cos(CRANK_TURN), math.sin(CRANK_TURN)))
    sideways = np.array((-direction[1], direction[0]))
    start = np.array(CRANK_AXIS)
    end = start + direction * CRANK_LENGTH
    outline = []
    distances = np.linspace(0.0, CRANK_LENGTH, 24)
    half_widths = 0.0095 + 0.0045 * (1.0 - distances / CRANK_LENGTH) ** 2
    for side, order in ((-1.0, slice(None)), (1.0, slice(None, None, -1))):
        for distance, half_width in zip(distances[order], half_widths[order], strict=True):
            outline.append(start + direction * distance + side * sideways * half_width)
    arm = extruded(outline, *around(CRANK_X, 0.0125))
    low, high = around(CRANK_X, 0.0165)
    for axis, radius in ((tuple(start), 0.0265), (tuple(end), 0.0165)):
        boss = ((low, radius - 0.002), (low + 0.002, radius), (high - 0.002, radius), (high, radius - 0.002))
        combine(arm, turned(axis, boss), "UNION")
    cut_bore(arm, tuple(start), CRANK_SHAFT + 0.0004)
    combine(arm, rod(tuple(end), CRANK_X - 0.012, 0.402, 0.0070), "UNION")
    combine(arm, turned(tuple(end), ((0.3925, 0.013), (0.3960, 0.013))), "UNION")
    reach = np.abs(direction * CRANK_LENGTH) + 0.0265 + 0.0165
    crank = iron_part("crank", (0.145, reach[1], reach[0]), arm, 0.0008, 3400, 1.3)

    profile = [
        (0.2800, 0.0120),
        (0.2815, 0.0140),
        (0.2870, 0.0150),
        (0.3100, 0.0182),
        (0.3400, 0.0188),
        (0.3700, 0.0172),
    ]
    profile += [(0.3860, 0.0150), (0.3905, 0.0140), (0.3920, 0.0120)]
    grip = turned(tuple(end), profile, 48)
    cut_bore(grip, tuple(end), 0.0073)

    def lay_out(points):
        away = points[:, 1:] - end
        angle, distance = np.arctan2(away[:, 1], away[:, 0]), np.hypot(away[:, 0], away[:, 1])
        cosine, sine, zero = np.cos(angle), np.sin(angle), np.zeros(len(points))
        axes = np.stack(
            [
                np.stack([zero, sine, -cosine], 1),
                np.stack([zero + 1, zero, zero], 1),
                np.stack([zero, cosine, sine], 1),
            ],
            1,
        )
        return np.stack([-angle * 0.0175, points[:, 0], distance - 0.0188], axis=1), axes

    size = (2.0 * math.pi * 0.0175, 0.112, 0.0115)
    return [
        crank,
        Part("grip", size, grip, WOOD, lay_out, 0.0008, 900, wrap=(2.0 * math.pi * 0.0175, 1), texel_density=1.3),
    ]


def make_timbers(random):
    timbers = []
    for side in (-1.0, 1.0):
        length = 0.580 + random.uniform(-0.012, 0.012)
        center = (side * FRAME_X, random.uniform(-0.004, 0.004), TIMBER_HEIGHT / 2.0)
        solid = rounded_box(center, (0.118, length, TIMBER_HEIGHT), 0.0035)

        def lay_out(points, center=center):
            axes = np.zeros((len(points), 3, 3))
            axes[:, 0, 0] = -1.0
            axes[:, 1, 1] = -1.0
            axes[:, 2, 2] = 1.0
            return np.stack([center[0] - points[:, 0], center[1] - points[:, 1], points[:, 2] - TIMBER_HEIGHT], 1), axes

        size = (0.118, length, TIMBER_HEIGHT)
        name = "right timber" if side > 0 else "left timber"
        timbers.append(
            Part(name, size, solid, WOOD, lay_out, 0.0015, 1800, lambda places: places[:, 2] < -TIMBER_HEIGHT + 0.0005)
        )
    return timbers


def make_parts(random):
    rope = Rope()
    hook, hook_x, sleeve_top = make_hook(rope)
    low = np.array((hook_x, *HOOK_EYE)) + (0.0, 0.0, 0.004)
    sleeve = tube(
        np.linspace(sleeve_top, low, 8), np.array([0.0072, 0.0082, 0.0082, 0.0080, 0.0080, 0.0082, 0.0082, 0.0074]), 20
    )
    combine(hook, sleeve, "UNION")
    spread = np.ptp(shapes.read_points(hook.data), axis=0)
    hook_part = iron_part("hook", (spread[0], spread[2], spread[1]), hook, 0.0006, 1500, 1.4)
    return [
        *make_timbers(random),
        make_frame(-1.0),
        make_frame(1.0),
        make_drum(),
        make_gear(),
        make_pinion(),
        make_ratchet(),
        make_pawl(),
        *make_shafts(random),
        *make_anchor_bolts(random),
        *make_crank(),
        rope.part(),
        hook_part,
    ]


def teeth_wear(original, part_names):
    """How far the teeth have rubbed each point bare, and how much grease has gathered there."""
    bare, grease = np.zeros(len(original)), np.zeros(len(original))
    for name, axis, root, tip in (
        ("gear", DRUM_AXIS, 0.1435, 0.155),
        ("pinion", CRANK_AXIS, 0.0287, 0.040),
        ("ratchet", DRUM_AXIS, 0.066, 0.075),
    ):
        own = part_names == name
        distance = np.hypot(original[own, 1] - axis[0], original[own, 2] - axis[1])
        bare[own] = smooth_step(distance, root + 0.10 * (tip - root), root + 0.45 * (tip - root))
        grease[own] = smooth_step(distance, root - 0.004, root) * smooth_step(distance, tip, root + 0.3 * (tip - root))
    for axis, reach in ((DRUM_AXIS, 0.050), (CRANK_AXIS, 0.042)):  # squeezed out of the bearings
        distance = np.hypot(original[:, 1] - axis[0], original[:, 2] - axis[1])
        near = smooth_step(distance + 0.007 * noise(original, 0.012, 3, seed=31), reach, reach - 0.018)
        grease = np.maximum(grease, 1.0 * near * np.isin(part_names, ("left frame", "right frame", "gear", "drum")))
    return bare, grease


def rust_runs(original, is_frame):
    """Rust that water has carried down the frames from the bolts and shafts."""
    streaks = smooth_step(noise(original, (0.02, 0.0045, 0.11), 3, seed=22), -0.45, 0.35)
    runs = np.zeros(len(original))
    for (y, z), width in (
        (TIE_RODS[0], 0.015),
        (TIE_RODS[1], 0.015),
        (TIE_RODS[2], 0.017),
        (CRANK_AXIS, 0.026),
        (DRUM_AXIS, 0.03),
    ):
        below = z - original[:, 2]
        side = np.abs(original[:, 1] - y + 0.004 * noise(original, 0.03, 2, seed=27))
        run = (
            smooth_step(side, width, 0.4 * width)
            * smooth_step(below, 0.0, 0.012)
            * np.exp(-np.maximum(below, 0.0) / 0.075)
        )
        runs = np.maximum(runs, run * streaks)
    return runs * is_frame


def rope_relief(places):
    """Three strands laid around each other, each of yarns that stand up in the light. Also how deep a point lies."""
    turn = 1.5 * (places[:, 0] / ROPE_RADIUS - 2.0 * math.pi * places[:, 1] / ROPE_LAY)
    groove = (1.0 - np.abs(np.cos(turn))) ** 1.6
    yarns = noise(places, (0.0016, 0.030, 1.0), 2, ridged=True, seed=41)
    return -0.0017 * groove + 0.00022 * yarns + 0.0004 * noise(places, (0.012, 0.05, 1.0), 2, seed=42), groove


def rope_shade(original):
    """How deep a point lies between two coils of its layer, where dirt gathers and no light gets."""
    distance = np.hypot(original[:, 1] - DRUM_AXIS[0], original[:, 2] - DRUM_AXIS[1])
    last_x = ROPE_START + (ROPE_TURNS - 1.0 / 48.0) * ROPE_PITCH
    coil = np.where(original[:, 0] > last_x - OUTER_TURNS * ROPE_PITCH * 1.02, OUTER_COIL, INNER_COIL)
    return smooth_step(distance, coil + 0.0035, coil + 0.0005) * smooth_step(distance, 0.075, 0.073)


def wood_relief(places, scan):
    grain = noise(places, (0.0034, 0.12, 0.0034), 3, 0.6, ridged=True, seed=3)
    crack_lines = np.abs(noise(places, (0.030, 0.60, 0.05), 3, 0.45, seed=4))
    cracks = smooth_step(crack_lines, 0.011, 0.0)
    cracks *= smooth_step(noise(places, (0.06, 0.25, 0.06), 2, seed=5), 0.05, 0.35)
    heights = 0.0006 * scan.sample(places[:, 0] + places[:, 2], places[:, 1]) - 0.00025 * grain - 0.0040 * cracks
    heights += 0.0007 * noise(places, (0.05, 0.22, 0.05), 3, seed=6)
    return heights - 0.0010 * smooth_step(noise(places, (0.012, 0.05, 0.012), 3, seed=7), 0.45, 0.62), cracks


def end_grain(original, names, normals):
    """Where a timber was sawn off, and how dark the growth ring is that each point there lies in."""
    side = np.where(original[:, 0] > 0.0, 1.0, -1.0)
    heart = np.stack([side * FRAME_X + 0.035 * side, np.full(len(side), -0.012)], axis=1)  # the tree's middle
    away = original[:, [0, 2]] - heart
    distance = np.hypot(away[:, 0], away[:, 1]) + 0.004 * noise(original, 0.045, 3, seed=35)
    phase = (distance / 0.0062 + 0.25 * noise(original, 0.03, 2, seed=36)) % 1.0
    rings = smooth_step(phase, 0.25, 0.85) * smooth_step(phase, 1.0, 0.93)
    angle = np.arctan2(away[:, 1], away[:, 0]) + 0.10 * noise(original, 0.03, 3, seed=37)
    splits = smooth_step(np.abs((angle * 5.0 / math.pi) % 1.0 - 0.5), 0.045, 0.0)  # drying opens it toward the bark
    splits *= smooth_step(noise(original, 0.05, 2, seed=38), -0.25, 0.25) * smooth_step(distance, 0.02, 0.05)
    is_end = np.isin(names, ("left timber", "right timber")) * smooth_step(np.abs(normals[:, 1]), 0.75, 0.92)
    return is_end, rings, splits


def make_sculpt(scans):
    random = np.random.default_rng(5)
    parts = make_parts(random)
    sculpt = Sculpt(parts, random)
    original = sculpt.points.copy()
    names = np.array([part.name for part in parts])[sculpt.part_index]
    cast, rusty, wood, rope = ((sculpt.material == kind).astype(np.float64) for kind in range(len(MATERIALS)))
    iron = cast + rusty
    is_frame = np.isin(names, ("left frame", "right frame")).astype(np.float64)
    grip = (names == "grip").astype(np.float64)
    timber = wood - grip

    # The corners of a casting are filled, its edges a little round; timbers are knocked about.
    hollow = smooth_step(sculpt.hollow(sculpt.normals(), 6), 0.0, 0.0006)
    sculpt.smooth(14, 0.5 * cast * hollow)
    edges = smooth_step(-sculpt.hollow(sculpt.normals(), 8), 0.00015, 0.0010)
    bare_teeth, grease = teeth_wear(original, names)
    sculpt.smooth(3, 0.35 * cast * (1.0 - 0.6 * bare_teeth) + 0.10 * rusty + 0.3 * wood)
    knocked = smooth_step(noise(original, 0.06, 3, seed=1), -0.2, 0.4)
    sculpt.smooth(12, 0.5 * timber * knocked * edges)

    wear = 0.80 * smooth_step(noise(original, 0.075, 5, 0.6, seed=8), 0.05, 0.45)
    wear += 0.42 * smooth_step(noise(original, 0.011, 4, 0.65, seed=9), 0.05, 0.6)
    wear += edges * (0.35 + 0.45 * smooth_step(noise(original, 0.03, 3, seed=10), -0.3, 0.4))
    wear += 0.30 * smooth_step(original[:, 2] + 0.03 * noise(original, 0.04, 3, seed=12), 0.16, 0.08)
    runs = rust_runs(original, is_frame)
    chipped = np.clip(wear + 0.35 * runs, 0.0, 1.0)
    paint = cast * (1.0 - bare_teeth) * (1.0 - chipped)

    pits = smooth_step(noise(original, 0.0050, 3, 0.6, seed=11), 0.15, 0.6)
    rough_cast = smooth_step(noise(original, 0.05, 3, seed=32), -0.35, 0.35)
    iron_heights = cast * (
        0.00004 * rough_cast * noise(original, 0.0035, 2, seed=13) + 0.0008 * noise(original, 0.040, 2, seed=14)
    )
    iron_heights *= 1.0 - bare_teeth
    iron_heights += 0.00055 * smooth_step(paint, 0.44, 0.50) - 0.00035 * pits * smooth_step(paint, 0.5, 0.3) * (
        1.0 - 0.7 * bare_teeth
    )
    # Hands and spanners keep some places smooth and dark, and the rust grows between them.
    fastener = rusty * (np.char.find(names, "bolt") >= 0) + np.isin(names, ("drum shaft", "crank shaft", "pawl pin"))
    fastener += np.char.startswith(names, "tie rod")
    crusted = smooth_step(noise(original, (0.045, 0.045, 0.045), 4, 0.6, seed=34), -0.12, 0.22) * (
        1.0 - 0.75 * fastener
    )
    crusted = np.maximum(crusted, cast)
    scale = noise(original, 0.013, 4, 0.55, seed=15)  # rust that has come off in flat flakes, layer under layer
    flaked = 0.5 * smooth_step(scale, 0.02, 0.07) + 0.5 * smooth_step(scale, 0.27, 0.32)
    rusted = crusted * iron * (1.0 - bare_teeth) * smooth_step(paint, 0.5, 0.3)
    iron_heights += rusted * (0.00045 * flaked - 0.00030 * smooth_step(noise(original, 0.0032, 2, seed=33), 0.25, 0.6))
    iron_heights -= (
        0.0006 * bare_teeth * edges * smooth_step(noise(original, 0.006, 2, seed=16), 0.2, 0.6)
    )  # nicked teeth
    rope_heights, groove = rope_relief(sculpt.places)
    wood_heights, cracks = wood_relief(sculpt.places, scans["wood"].height_map())
    is_end, rings, splits = end_grain(original, names, sculpt.blur(sculpt.normals(), 4))
    end_heights = -0.0005 * rings - 0.0035 * splits + 0.0005 * noise(original, (0.004, 1.0, 0.010), 3, seed=39)
    wood_heights = wood_heights * (1.0 - is_end) + end_heights * is_end
    cracks = np.maximum(cracks * (1.0 - is_end), splits * is_end)
    sculpt.displace(
        sculpt.normals(),
        iron * iron_heights + rope * rope_heights + timber * wood_heights + grip * 0.12 * wood_heights,
    )
    sculpt.finish()

    normals = sculpt.normals()
    occlusion = sculpt.ambient_occlusion(0.10)
    crevices = smooth_step(sculpt.hollow(normals, 24), 0.0002, 0.0018)
    sharp = smooth_step(-sculpt.blur(sculpt.hollow(normals, 10), 2), 0.00015, 0.0010)
    handled = np.isin(names, ("crank", "hook", "pawl")).astype(np.float64)
    upward = np.clip(sculpt.blur(normals, 6)[:, 2], 0.0, 1.0)
    part_count = len(parts)
    sculpt.paint_masks(
        {
            "occlusion": occlusion,
            "iron": iron,
            "wood": wood,
            "paint": paint,
            "teeth": bare_teeth,
            "grease": np.clip(grease, 0.0, 1.0) * iron,
            "edges": sharp,
            "grime": np.clip(smooth_step(occlusion, 0.80, 0.25) * 0.8 + crevices * 0.55, 0.0, 1.0),
            "runs": runs,
            "handled": handled,
            "grip": grip,
            "groove": np.maximum(groove, rope_shade(original)) * rope,
            "flaked": flaked * rusted,
            "smooth_iron": rusty * (1.0 - crusted),
            "cracks": cracks * timber,
            "end_grain": is_end,
            "rings": rings,
            "dust": upward**3 * smooth_step(noise(original, 0.05, 4, 0.6, seed=24), -0.5, 0.3),
            "dark_rust": smooth_step(noise(original, 0.022, 4, 0.7, seed=23), -0.35, 0.45),
            "faded": smooth_step(noise(original, 0.09, 3, seed=25), -0.4, 0.4),
            "stains": smooth_step(noise(sculpt.places, (0.04, 0.20, 0.04), 4, 0.6, seed=17), 0.0, 0.5),
            "part_tone": random.uniform(0.0, 1.0, part_count)[sculpt.part_index],
        }
    )
    return sculpt


def iron_color(graph, scans, painted, bare, dark_grease):
    mix, mask = graph.mix, graph.mask
    rust = graph.scan(scans["rust"].color, scans["rust"].size_m).adjust(0.92, 0.72)
    rust = mix(rust, (0.050, 0.026, 0.018, 1.0), mask("dark_rust") * 0.70)
    rust = mix(rust.adjust(0.95, 0.55), rust.adjust(1.0, 1.25), mask("flaked"))
    rust = mix(rust, (0.190, 0.078, 0.030, 1.0), graph.noise(300.0, 5.0).remap(0.54, 0.72) * 0.5)
    rust = mix(rust.adjust(0.9, 0.75), rust.adjust(1.0, 1.15), mask("part_tone"))
    rust = mix(rust, (0.170, 0.066, 0.024, 1.0), mask("runs") * 0.65)
    paint = graph.scan(scans["paint"].color, scans["paint"].size_m).adjust(0.62, 0.95, 0.53)
    paint = mix(paint, paint.adjust(0.55, 1.45), mask("faded") * 0.55)
    # Rain has carried rust and dirt down the paint.
    streaks = graph.noise(130.0, 4.0, (1.0, 0.06, 1.0)).remap(0.50, 0.72)
    paint = mix(paint, (0.072, 0.050, 0.030, 1.0), streaks * mask("faded") * 0.55)
    paint = mix(paint, (0.040, 0.034, 0.024, 1.0), mask("grime") * graph.noise(40.0, 5.0).remap(0.30, 0.60) * 0.85)
    paint = mix(paint, (0.120, 0.060, 0.028, 1.0), mask("runs") * graph.noise(70.0, 4.0).remap(0.3, 0.6) * 0.75)
    halo = (mask("paint") + (graph.noise(95.0, 8.0) - 0.5) * 0.55).remap(0.72, 0.46)  # rust creeps under the paint
    paint = mix(paint, (0.095, 0.052, 0.028, 1.0), halo * painted * 0.55)
    oxide = mix((0.050, 0.036, 0.030, 1.0), (0.115, 0.075, 0.055, 1.0), graph.noise(90.0, 7.0).remap(0.38, 0.66))
    rust = mix(rust, oxide, mask("smooth_iron") * 0.85)
    color = mix(rust, paint, painted)
    steel = mix((0.150, 0.138, 0.126, 1.0), (0.290, 0.274, 0.255, 1.0), graph.noise(60.0, 5.0).remap(0.35, 0.65))
    color = mix(color, steel, bare)
    return mix(color, (0.020, 0.015, 0.011, 1.0), dark_grease * 0.88)


def wood_color(graph, scan, grain):
    mix, mask = graph.mix, graph.mask
    color = mix(graph.scan(scan.color, scan.size_m).adjust(0.60, 2.4), (0.30, 0.25, 0.20, 1.0), 1.0, "DARKEN")
    color = mix(color, color.adjust(0.7, 0.40), mask("stains") * 0.65)
    fine_tone = mix((0.33, 0.33, 0.33, 1.0), (0.64, 0.64, 0.64, 1.0), grain.remap(0.3, 0.7))
    color = mix(color, fine_tone, 0.6, "OVERLAY")
    color = mix(color, (0.018, 0.012, 0.008, 1.0), mask("cracks") * 0.85)
    sawn = mix((0.205, 0.160, 0.115, 1.0), (0.085, 0.060, 0.042, 1.0), mask("rings") * 0.8)
    sawn = mix(sawn, sawn.adjust(0.7, 0.45), mask("stains") * 0.6)
    color = mix(color, sawn, mask("end_grain"))
    color = mix(color, (0.018, 0.012, 0.008, 1.0), mask("cracks") * mask("end_grain") * 0.85)
    polished = mix(color.adjust(1.5, 0.80), (0.070, 0.036, 0.018, 1.0), 0.45)
    return mix(color, polished, mask("grip"))


def rope_color(graph):
    mix, mask = graph.mix, graph.mask
    yarns = graph.noise(700.0, 3.0, (1.0, 0.05, 1.0)).remap(0.3, 0.7)
    color = mix((0.120, 0.086, 0.050, 1.0), (0.350, 0.275, 0.175, 1.0), yarns)
    color = mix(color, color.adjust(0.75, 0.50), mask("stains") * 0.7)
    return mix(color, (0.030, 0.020, 0.012, 1.0), mask("groove") * 0.85)


def make_surface(sculpt, scans):
    graph = SurfaceGraph(sculpt)
    mix, mask = graph.mix, graph.mask
    iron, wood = mask("iron"), mask("wood")
    grain = graph.noise(260.0, 4.0, (1.0, 0.035, 1.0))
    fine = graph.noise(420.0, 4.0)
    flakes = graph.noise(95.0, 8.0) - 0.5
    painted = (mask("paint") + flakes * 0.55).remap(0.44, 0.50)
    scuffs = graph.noise(55.0, 6.0)
    bare = mask("teeth") * scuffs.remap(0.30, 0.52) * 0.9 + mask("edges") * scuffs.remap(0.40, 0.56) * 0.8
    bare = (
        (bare + mask("smooth_iron") * mask("handled") * scuffs.remap(0.42, 0.62) * 0.45).remap(0.0, 1.0)
        * (1.0 - painted)
        * iron
    )
    grease = (mask("grease") + flakes * 0.8).remap(0.25, 0.75)

    color = mix(rope_color(graph), wood_color(graph, scans["wood"], grain), wood)
    color = mix(color, iron_color(graph, scans, painted, bare, grease), iron)
    color = mix(color, (0.024, 0.018, 0.013, 1.0), mask("grime") * 0.60)
    specks = graph.noise(170.0, 4.0).remap(0.36, 0.62)
    color = mix(color, (0.190, 0.150, 0.105, 1.0), mask("dust") * specks * (1.0 - bare) * 0.34)

    normal = graph.bump(graph.scan(scans["wood"].height, scans["wood"].size_m), 0.0030, wood * 0.7)
    normal = graph.bump(grain, 0.0006, wood * 0.5, normal)
    normal = graph.bump(fine, 0.0003, iron * (1.0 - painted) * (1.0 - bare * 0.7) * 0.6, normal)
    normal = graph.bump(painted, 0.0004, iron * 0.9, normal)

    iron_roughness = (
        0.84
        - painted * 0.30
        + fine * 0.10
        - bare * 0.46
        - grease * 0.40
        - mask("smooth_iron") * 0.26
        + mask("dust") * specks * 0.12
    )
    wood_roughness = 0.88 - mask("grip") * 0.40 + grain.remap(0.3, 0.7) * 0.08
    roughness = graph.gray(mix(mix((0.95, 0.95, 0.95, 1.0), wood_roughness, wood), iron_roughness, iron))
    metallic = bare * (1.0 - grease)
    return graph, Surface(color, normal, mask("occlusion"), roughness, metallic)
