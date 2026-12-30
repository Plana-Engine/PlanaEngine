# SPDX-License-Identifier: GPL-3.0-or-later
"""An old oak barrel, 0.9 m tall: 24 staves, a lid of 6 boards and 6 riveted hoops of strip steel, brown with rust.

Built after photos of real casks: staves planed to one round belly with joints as thin as a hair, straight oak grain
without knots, gray and brown stains, thin flat hoops, and rust on the wood where a hoop sat before it was driven on."""

import math
from dataclasses import dataclass

import numpy as np
from model_kit.fields import angle_between, noise, smooth_step
from model_kit.sculpt import Material, Part, Sculpt
from model_kit.shapes import combine, disc, ellipsoid, knock_off_chip, rounded_box, solid_from_rings
from model_kit.surface import Scan, Surface, SurfaceGraph

GAME = "showcase"
TEXTURE_SIZE = 2048
SCANS = {
    "wood": Scan(
        "fine_grained_wood",
        "4k",
        0.6,
        "0835fce342e50530b8b956fdebeac806b02d50b0cbe3bcd562ee0abe66750673",
        color_channel="col",
    ),
    "rust": Scan(
        "rust_coarse_01",
        "2k",
        1.1,
        "850d973617b37316139dd4dbbfacedff7e4c79a55523d1e8665079f4385595c5",
        "1b6c114ee36c89bf9cf86f4e55028346c59e5e6a0e8b0351c3a5b788278ac393",
    ),
}

MATERIALS = (Material("Wood", "wood", 0.9, 0.005), Material("Iron", "rust", 0.5))
WOOD, IRON = 0, 1
HEIGHT = 0.90
MIDDLE = HEIGHT / 2
STAVE_COUNT = 24
STAVE_THICKNESS = 0.020
CHIPPED_STAVE_COUNT = 4
LID_BOARD_COUNT = 6
LID_CENTER_Z = HEIGHT - 0.047
LID_THICKNESS = 0.020
LID_TOP_Z = LID_CENTER_Z + LID_THICKNESS / 2.0
HOOP_THICKNESS = 0.0030
RIVET_RADIUS = 0.0075
RIVET_HEIGHT = 0.0038
RIVET_TURNS = (0.007, 0.020)  # from the start of the hoop, as a share of one turn
HOOP_SLANT_M = 0.0025  # a hoop is driven down by hand, never quite level
LAP_END_TURN = 0.028  # the hoop's two ends lie over each other up to here


@dataclass(frozen=True)
class Hoop:
    center_z: float
    width: float
    lap_angle: float  # where its two ends meet

    def angle_at(self, turn):
        return self.lap_angle + turn * 2.0 * math.pi

    def slant_at(self, angle):
        return HOOP_SLANT_M * np.sin(angle + self.center_z * 40.0)


HOOPS = (
    Hoop(0.036, 0.046, -1.90),
    Hoop(0.140, 0.036, -1.30),
    Hoop(0.285, 0.036, -2.30),
    Hoop(0.615, 0.036, -1.75),
    Hoop(0.760, 0.036, -1.15),
    Hoop(0.862, 0.046, -2.05),
)


def belly_radius(z):
    return 0.338 - 0.062 * ((np.asarray(z) - MIDDLE) / MIDDLE) ** 2


def on_circle(radius, angle, z):
    return (radius * math.cos(angle), radius * math.sin(angle), z)


def around_belly(center_angle, thickness=0.0):
    """A piece bent around the barrel: across runs with the angle, along goes up, out is the distance to the belly."""

    def lay_out(points):
        angle = np.arctan2(points[:, 1], points[:, 0])
        radius = belly_radius(points[:, 2])
        slope = -0.124 * (points[:, 2] - MIDDLE) / MIDDLE**2
        length = np.sqrt(1.0 + slope**2)
        cosine, sine, zero = np.cos(angle), np.sin(angle), np.zeros(len(points))
        across = np.stack([-sine, cosine, zero], axis=1)
        along = np.stack([cosine * slope, sine * slope, zero + 1.0], axis=1) / length[:, None]
        out = np.stack([cosine, sine, -slope], axis=1) / length[:, None]
        distance = np.hypot(points[:, 0], points[:, 1]) - radius - thickness
        places = np.stack([angle_between(angle, center_angle) * radius, points[:, 2], distance], axis=1)
        return places, np.stack([across, along, out], axis=1)

    return lay_out


def on_lid(center_y):
    def lay_out(points):
        axes = np.zeros((len(points), 3, 3))
        axes[:, 0, 1] = 1.0
        axes[:, 1, 0] = -1.0
        axes[:, 2, 2] = 1.0
        return np.stack([points[:, 1] - center_y, -points[:, 0], points[:, 2] - LID_TOP_Z], axis=1), axes

    return lay_out


def make_staves(random):
    widths = random.uniform(0.75, 1.3, STAVE_COUNT)
    edges = np.r_[0.0, np.cumsum(widths)] * 2.0 * math.pi / widths.sum() + 0.2
    solids = []
    for start, end in zip(edges[:-1], edges[1:], strict=True):
        lift = random.uniform(-0.0006, 0.0006)
        top = HEIGHT + random.normal(0.0, 0.0012)
        rounding = random.uniform(0.0012, 0.0032)

        def ring(t, start=start, end=end, lift=lift, top=top, rounding=rounding):
            """A joint as thin as a hair runs between two staves. The rim thins out toward the inside."""
            radius = float(belly_radius(t * top)) + lift
            gap, bevel = 0.0004 / radius, rounding / radius
            overlap = -0.0003 / radius  # behind the joint, so that no light comes through
            inside = STAVE_THICKNESS - 0.005 * max(0.0, (t * top - LID_TOP_Z - 0.008) / 0.029)
            left = [(overlap, inside), (overlap, 0.007), (gap, 0.0012), (bevel, 0.0)]
            face = [start + bevel + (end - start - 2.0 * bevel) * step / 7.0 for step in range(1, 7)]
            profile = [(start + angle, depth) for angle, depth in left]
            profile += [(angle, 0.0) for angle in face]
            profile += [(end - angle, depth) for angle, depth in reversed(left)]
            return [on_circle(radius - depth, angle, t * top) for angle, depth in profile]

        solids.append(solid_from_rings(ring, 60))
    for index in random.choice(STAVE_COUNT, CHIPPED_STAVE_COUNT, replace=False):
        angle = random.uniform(edges[index], edges[index + 1])
        place = on_circle(float(belly_radius(HEIGHT)) + 0.004, angle, HEIGHT + 0.006)
        knock_off_chip(solids[index], place, random.uniform(0.009, 0.014), random)

    def is_unseen(places):
        along, out = places[:, 1], places[:, 2]
        is_hidden = (out < -0.0085) & (along < 0.835)
        for hoop in HOOPS:
            is_hidden |= (out > -0.0010) & (np.abs(along - hoop.center_z) < hoop.width / 2.0 - 0.005 - HOOP_SLANT_M)
        return is_hidden

    centers = (edges[:-1] + edges[1:]) / 2.0
    return [
        Part(
            f"stave {index}",
            (float((edges[index + 1] - edges[index]) * belly_radius(MIDDLE)), HEIGHT, STAVE_THICKNESS),
            solid,
            WOOD,
            around_belly(centers[index]),
            0.0014,
            900,
            is_unseen,
        )
        for index, solid in enumerate(solids)
    ]


def make_lid(random):
    radius = float(belly_radius(HEIGHT - 0.045)) - 0.012
    edges = np.r_[0.0, np.cumsum(random.uniform(0.8, 1.3, LID_BOARD_COUNT))]
    edges = edges / edges[-1] * 2.0 * radius - radius
    parts = []
    for index, (start, end) in enumerate(zip(edges[:-1], edges[1:], strict=True)):
        center_y = (start + end) / 2.0
        board = disc((0.0, 0.0, LID_CENTER_Z), radius, LID_THICKNESS)
        combine(
            board, rounded_box((0.0, center_y, LID_CENTER_Z), (1.0, end - start - 0.0010, 1.0), 0.0012), "INTERSECT"
        )
        nearest = 0.0 if start < 0.0 < end else min(abs(start), abs(end))
        size = (end - start, 2.0 * math.sqrt(radius**2 - nearest**2), LID_THICKNESS)
        lay_out = on_lid(center_y)
        parts.append(
            Part(f"lid {index}", size, board, WOOD, lay_out, 0.0016, 600, lambda places: places[:, 2] < -0.010)
        )
    return parts


def make_hoop(hoop):
    edge = HOOP_THICKNESS - 0.0004
    profile = (
        (-0.5, 0.0),
        (-0.5, edge),
        (-0.47, HOOP_THICKNESS),
        (0.0, HOOP_THICKNESS),
        (0.47, HOOP_THICKNESS),
        (0.5, edge),
        (0.5, 0.0),
    )

    def ring(t):
        angle = hoop.angle_at(t)
        wobble = hoop.slant_at(angle)
        lap = HOOP_THICKNESS if t < LAP_END_TURN else 0.0
        points = []
        for up, thickness in profile:
            z = hoop.center_z + up * hoop.width + wobble
            radius = float(belly_radius(z)) + 0.0008 + thickness + (lap if thickness > 0.0 else 0.0)
            points.append(on_circle(radius, angle, z))
        return points

    band = solid_from_rings(ring, 480, is_loop=True)
    length = 2.0 * math.pi * float(belly_radius(hoop.center_z))
    lowest, highest = (hoop.center_z + side * (hoop.width / 2.0 + HOOP_SLANT_M) for side in (-1.0, 1.0))
    widest = 2.0 * math.pi * float(np.max(belly_radius(np.array([lowest, hoop.center_z, highest]))))
    size = (widest, highest - lowest, 2.0 * HOOP_THICKNESS)
    lay_out = around_belly(0.0, 0.0008)
    name = f"hoop at {hoop.center_z:.3f} m"
    return Part(name, size, band, IRON, lay_out, 0.0008, 3000, lambda places: places[:, 2] < 0.0008, (length, 3), 1.6)


def make_rivets(random, hoop):
    rivets = []
    for turn in RIVET_TURNS:
        angle = hoop.angle_at(turn)
        z = hoop.center_z + hoop.slant_at(angle) + random.normal(0.0, 0.0010)
        out = 0.0008 + 2.0 * HOOP_THICKNESS
        width, height = RIVET_RADIUS * random.uniform(0.92, 1.08), RIVET_HEIGHT * random.uniform(0.75, 1.05)
        center = on_circle(float(belly_radius(z)) + out, angle, z)
        rivet = ellipsoid(center, (height, width, width), angle)
        name, size = f"rivet of the hoop at {hoop.center_z:.3f} m", (2.0 * width, 2.0 * width, 2.0 * height)
        lay_out = around_belly(angle, out)
        rivets.append(
            Part(name, size, rivet, IRON, lay_out, 0.0004, 180, lambda places: places[:, 2] < -0.0008, None, 2.0)
        )
    return rivets


@dataclass(frozen=True)
class HoopPlaces:
    """Where each point lies on the hoops, before the sculpt moves it."""

    height: np.ndarray  # -1 at the lower edge of its hoop, 1 at the upper one
    rivet_distance: np.ndarray
    lap_distance: np.ndarray


def find_hoop_places(points, is_iron):
    angle = np.arctan2(points[:, 1], points[:, 0])
    height, rivet, lap = np.zeros(len(points)), np.full(len(points), 9.0), np.full(len(points), 9.0)
    for hoop in HOOPS:
        near = is_iron & (np.abs(points[:, 2] - hoop.center_z) < 0.6 * hoop.width)
        up = points[near, 2] - hoop.center_z - hoop.slant_at(angle[near])
        radius = float(belly_radius(hoop.center_z))
        height[near] = up / (hoop.width / 2.0)
        for turn in RIVET_TURNS:
            around = angle_between(angle[near], hoop.angle_at(turn)) * radius
            rivet[near] = np.minimum(rivet[near], np.hypot(around, up))
        for turn in (0.0, LAP_END_TURN):
            lap[near] = np.minimum(lap[near], np.abs(angle_between(angle[near], hoop.angle_at(turn))) * radius)
    return HoopPlaces(height, rivet, lap)


def round_worn_edges(sculpt, original, wood):
    """Returns where the wood has an edge."""
    sculpt.smooth(2, 0.5 * wood + 0.25 * (1.0 - wood))
    edges = smooth_step(-sculpt.hollow(sculpt.normals(), 8), 0.00015, 0.0010)
    wear = smooth_step(noise(original, 0.07, 3, seed=1), -0.3, 0.4)
    sculpt.smooth(10, 0.5 * wood * wear * edges)
    return edges * wood
    sculpt.smooth(1, 0.3 * (1.0 - wood))


def wood_relief(sculpt, original, scan, edges):
    """Heights in meters, how weathered the wood is, and where it is cracked."""
    places, z = sculpt.places, original[:, 2]
    weathered = smooth_step(noise(places, (0.05, 0.35, 1.0), 3, seed=2), -0.5, 0.3)
    grain = noise(places, (0.0032, 0.11, 1.0), 3, 0.6, ridged=True, seed=3)
    crack_lines = np.abs(noise(places, (0.022, 0.55, 1.0), 3, 0.45, seed=4))
    near_end = 0.5 * smooth_step(z, 0.70, 0.9)
    cracks = smooth_step(crack_lines - 0.012 * (0.35 + near_end), 0.010, -0.004)
    cracks *= smooth_step(noise(places, (0.05, 0.30, 1.0), 2, seed=5), 0.30 - 0.5 * near_end, 0.55 - 0.5 * near_end)
    heights = 0.0005 * scan.sample(places[:, 0], places[:, 1]) * (0.5 + 0.5 * weathered)
    heights -= 0.0002 * grain * weathered + 0.0030 * cracks
    heights += 0.0005 * noise(places, (0.05, 0.22, 1.0), 3, seed=6)
    heights -= 0.0007 * smooth_step(noise(places, (0.012, 0.05, 1.0), 3, seed=7), 0.55, 0.66)  # splinters
    heights -= 0.0016 * edges * smooth_step(noise(places, (0.008, 0.030, 1.0), 3, seed=19), 0.15, 0.45)  # chipped edges
    return heights, weathered, cracks


def iron_relief(sculpt, original, scan, hoops):
    """Heights in meters and how rusty the iron is: rust starts at edges, rivets and the lap."""
    seeds = 0.62 * smooth_step(np.abs(hoops.height), 0.35, 1.05)
    seeds += 0.30 * smooth_step(-hoops.height, -0.2, 1.0)
    seeds += 0.75 * smooth_step(np.abs(hoops.rivet_distance - 0.0105), 0.010, 0.0)
    seeds += 0.60 * smooth_step(hoops.lap_distance, 0.022, 0.0)
    spread = 0.75 * noise(original, 0.10, 3, 0.55, seed=8) + 0.70 * noise(original, 0.013, 5, 0.75, seed=9)
    rust = smooth_step(seeds + spread, -0.70, 0.35)
    heights = 0.0003 * noise(original, 0.045, 2, seed=10)
    heights += 0.00012 * scan.sample(sculpt.places[:, 0], sculpt.places[:, 1])
    heights -= 0.0003 * rust * smooth_step(noise(original, 0.0045, 3, 0.6, seed=11), 0.20, 0.6)  # pits
    heights -= 0.0005 * smooth_step(noise(original, 0.018, 2, seed=13), 0.55, 0.75)  # dents
    hammered = smooth_step(hoops.rivet_distance, 0.0075, 0.0060)
    heights += 0.0005 * hammered * noise(original, 0.005, 2, seed=26)
    return heights, rust


def water_marks(original, places):
    """Dark damp under and on the hoops, and the rust that runs down from them."""
    angle, z = np.arctan2(original[:, 1], original[:, 0]), original[:, 2]
    zero = np.zeros(len(original))
    damp, rust_run, contact = zero.copy(), zero.copy(), zero.copy()
    streaks = smooth_step(noise(np.stack([angle * 0.33, z, zero], 1), (0.0045, 0.10, 1.0), 3, seed=22), -0.5, 0.35)
    for hoop in HOOPS:
        up = z - hoop.center_z - hoop.slant_at(angle)
        below, above = -up - hoop.width / 2.0, up - hoop.width / 2.0
        contact = np.maximum(contact, np.exp(-np.maximum(np.maximum(below, above), 0.0) / 0.0045))
        starts_below, starts_above = smooth_step(below, -0.004, 0.001), smooth_step(above, -0.004, 0.001)
        damp = np.maximum(damp, starts_below * np.exp(-np.maximum(below, 0.0) / 0.045))
        damp = np.maximum(damp, 0.55 * starts_above * np.exp(-np.maximum(above, 0.0) / 0.008))
        line = np.stack([angle * 0.33, zero + hoop.center_z, zero], 1)
        sources = smooth_step(noise(line, (0.030, 1.0, 1.0), 4, 0.7, seed=21), -0.05, 0.35)
        for turn in (*RIVET_TURNS, LAP_END_TURN):
            around = np.abs(angle_between(angle, hoop.angle_at(turn))) * 0.33
            sources = np.maximum(sources, smooth_step(around, 0.011, 0.002))
        rust_run = np.maximum(rust_run, sources * starts_below * np.exp(-np.maximum(below, 0.0) / 0.075) * streaks)
    fibers = noise(np.stack([places[:, 0], z, zero], 1), (0.010, 0.30, 1.0), 3, seed=14)
    return damp * (0.35 + 0.65 * smooth_step(fibers, -0.2, 0.4)), rust_run, contact


def old_hoop_marks(original):
    """Where hoops sat before they were driven tighter, a band of rust and dirt is left on the wood."""
    angle, z = np.arctan2(original[:, 1], original[:, 0]), original[:, 2]
    around = np.stack([angle * 0.33, z, np.zeros(len(original))], 1)
    marks = np.zeros(len(original))
    for index, hoop in enumerate(HOOPS):
        shift = (0.024 + 0.010 * math.sin(5.0 * index)) * (1.0 if hoop.center_z < MIDDLE else -1.0)
        ragged = 0.010 * noise(around, 0.035, 4, 0.6, seed=30 + index)
        distance = np.abs(z - hoop.center_z - shift + ragged) - hoop.width / 2.0
        kept = smooth_step(noise(around, (0.09, 0.03, 1.0), 4, 0.6, seed=40 + index), -0.45, 0.35)
        marks = np.maximum(marks, smooth_step(distance, 0.004, -0.004) * kept)
    return marks


def make_sculpt(scans):
    random = np.random.default_rng(5)
    parts = [*make_staves(random), *make_lid(random), *map(make_hoop, HOOPS)]
    for hoop in HOOPS:
        parts += make_rivets(random, hoop)
    sculpt = Sculpt(parts, random)
    original = sculpt.points.copy()
    z = original[:, 2]
    is_iron = sculpt.material == IRON
    iron = is_iron.astype(np.float64)
    wood = 1.0 - iron
    hoops = find_hoop_places(original, is_iron)

    wood_edges = round_worn_edges(sculpt, original, wood)
    wood_heights, weathered, cracks = wood_relief(sculpt, original, scans["wood"].height_map(), wood_edges)
    iron_heights, rust = iron_relief(sculpt, original, scans["rust"].height_map(), hoops)
    sculpt.displace(sculpt.normals(), wood * wood_heights + iron * iron_heights)
    sculpt.finish()

    normals = sculpt.normals()
    occlusion = sculpt.ambient_occlusion(0.12)
    crevices = smooth_step(sculpt.hollow(normals, 30), 0.0002, 0.0022)
    damp, rust_run, contact = water_marks(original, sculpt.places)
    from_middle = smooth_step(np.hypot(original[:, 0], original[:, 1]), 0.30, 0.338)
    foot = z + 0.10 * noise(original, (0.05, 0.05, 0.25), 3, seed=15)
    part_count = len(sculpt.parts)
    sculpt.paint_masks(
        {
            "occlusion": occlusion,
            "iron": iron,
            "rust": rust * iron,
            "hoop_rim": smooth_step(np.abs(hoops.height), 0.86, 0.98) * iron,
            "edges": smooth_step(-sculpt.blur(sculpt.hollow(normals, 10), 2), 0.0002, 0.0011),
            "grime": np.clip(smooth_step(occlusion, 0.85, 0.35) * 0.8 + crevices * 0.5, 0.0, 1.0),
            "wet_foot": smooth_step(foot, 0.20, -0.04),
            "damp": damp * wood,
            "contact": contact * wood,
            "rust_run": rust_run * wood,
            "cracks": cracks * wood,
            "old_hoop": old_hoop_marks(original) * wood,
            "stains": smooth_step(noise(sculpt.places, (0.045, 0.22, 1.0), 4, 0.6, seed=17), 0.05, 0.50) * wood,
            "gray": smooth_step(noise(sculpt.places, (0.10, 0.45, 1.0), 3, seed=18), -0.45, 0.35) * wood,
            "handled": smooth_step(noise(original, 0.13, 3, seed=16) + 0.3 * from_middle, 0.05, 0.5) * wood,
            "weathered": weathered,
            "faded_board": random.uniform(0.0, 1.0, part_count)[sculpt.part_index],
            "dark_board": random.uniform(0.0, 1.0, part_count)[sculpt.part_index],
            "dark_rust": smooth_step(
                noise(original, 0.02, 4, 0.7, seed=23) + 0.8 * noise(original, (0.09, 0.09, 0.03), 2, seed=25),
                -0.4,
                0.5,
            ),
            "seams": np.maximum(
                0.6 * smooth_step(np.abs(hoops.rivet_distance - 0.0080), 0.0012, 0.0002),
                smooth_step(hoops.lap_distance, 0.0012, 0.0002),
            )
            * iron,
            "dust": smooth_step(z + 0.03 * noise(original, 0.03, 3, seed=24), 0.075, 0.0) * wood,
        }
    )
    return sculpt


def wood_color(graph, scan, grain):
    mix, mask = graph.mix, graph.mask
    scanned = mix(graph.scan(scan.color, scan.size_m).adjust(0.90, 3.9), (0.31, 0.25, 0.19, 1.0), 1.0, "DARKEN")
    grayed = scanned.adjust(0.34, 0.95)
    color = mix(scanned, grayed, mask("gray") * 0.55 + 0.25)
    color = mix(color, color.adjust(0.95, 1.38), mask("faded_board"))
    color = mix(color, color.adjust(1.15, 0.60, 0.492), mask("dark_board") * 0.8)
    color = mix(color, color.adjust(0.75, 0.42), mask("stains") * 0.62)
    fine_tone = mix((0.33, 0.33, 0.33, 1.0), (0.64, 0.64, 0.64, 1.0), grain.remap(0.3, 0.7))
    color = mix(color, fine_tone, 0.60, "OVERLAY")
    color = mix(color, (0.40, 0.31, 0.21, 1.0), mask("edges") * 0.25)
    color = mix(color, color.adjust(1.1, 0.66), mask("handled") * 0.35)
    streaks = graph.noise(90.0, 3.0, (1.0, 0.12, 1.0)).remap(0.25, 0.55)
    color = mix(color, (0.105, 0.056, 0.030, 1.0), mask("old_hoop") * (streaks * 0.45 + 0.20))
    color = mix(color, (0.018, 0.012, 0.008, 1.0), mask("cracks") * 0.85)
    color = mix(color, (0.040, 0.027, 0.018, 1.0), mask("damp") * 0.62)
    color = mix(color, (0.150, 0.058, 0.020, 1.0), mask("rust_run") * streaks * 0.92)
    color = mix(color, (0.050, 0.040, 0.029, 1.0), mask("wet_foot") * 0.45)
    color = mix(color, (0.022, 0.014, 0.010, 1.0), mask("contact") * 0.80)
    dust_specks = graph.noise(150.0, 4.0).remap(0.38, 0.6)
    return mix(color, (0.16, 0.125, 0.085, 1.0), mask("dust") * dust_specks * 0.5)


def iron_color(graph, scan, rusted, bare):
    mix, mask = graph.mix, graph.mask
    iron = mix((0.052, 0.038, 0.032, 1.0), (0.108, 0.080, 0.066, 1.0), graph.noise(38.0, 5.0).remap(0.35, 0.65))
    rust = graph.scan(scan.color, scan.size_m).adjust(0.86, 0.62)
    rust = mix(rust, (0.050, 0.024, 0.017, 1.0), mask("dark_rust") * 0.78)
    rust = mix(rust, (0.165, 0.066, 0.026, 1.0), graph.noise(300.0, 5.0).remap(0.54, 0.72) * 0.55)
    rust = mix(rust, (0.030, 0.018, 0.014, 1.0), graph.noise(520.0, 3.0).remap(0.62, 0.76) * 0.4)
    rust = mix(rust.adjust(0.95, 0.72), rust.adjust(1.0, 1.22), mask("faded_board"))
    color = mix(iron, rust, rusted)
    color = mix(color, (0.016, 0.010, 0.008, 1.0), mask("seams") * 0.75)
    return mix(color, (0.36, 0.31, 0.27, 1.0), bare * 0.85)


def make_surface(sculpt, scans):
    graph = SurfaceGraph(sculpt)
    mix, mask = graph.mix, graph.mask
    iron = mask("iron")
    wood = 1.0 - iron
    grain = graph.noise(260.0, 4.0, (1.0, 0.035, 1.0))
    fine = graph.noise(420.0, 4.0)
    flakes = graph.noise(95.0, 8.0) - 0.5
    rust = (mask("rust") + flakes * 1.7).remap(0.30, 0.55)  # eats into the dark mill scale flake by flake
    bare = (mask("edges") + mask("hoop_rim") * 0.8) * graph.noise(60.0, 5.0).remap(0.46, 0.60) * iron

    color = mix(wood_color(graph, scans["wood"], grain), iron_color(graph, scans["rust"], rust, bare), iron)
    color = mix(color, (0.026, 0.020, 0.015, 1.0), mask("grime") * 0.60)

    normal = graph.bump(graph.scan(scans["wood"].height, scans["wood"].size_m), 0.0030, wood * 0.8)
    normal = graph.bump(grain, 0.0006, wood * 0.6, normal)
    normal = graph.bump(fine, 0.0003, iron * 0.5, normal)
    normal = graph.bump(rust, 0.0003, iron * 0.8, normal)

    wood_roughness = 0.80 - mask("handled") * 0.30 + grain.remap(0.3, 0.7) * 0.10
    iron_roughness = rust * 0.20 + 0.54 + fine * 0.10 + mask("dark_rust") * 0.12 - bare * 0.32
    roughness = graph.gray(mix(wood_roughness, iron_roughness, iron))
    metallic = iron * (bare + (1.0 - bare) * (1.0 - rust * 0.95) * 0.5)
    return graph, Surface(color, normal, mask("occlusion"), roughness, metallic)
