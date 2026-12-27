# SPDX-License-Identifier: GPL-3.0-or-later
"""An old oak barrel, 0.9 m tall: 19 staves, a lid of 6 boards and 6 riveted iron hoops that rust and drip."""

import math
from dataclasses import dataclass

import numpy as np
from model_kit.fields import angle_between, noise, smooth_step
from model_kit.sculpt import Part, Sculpt
from model_kit.shapes import combine, disc, ellipsoid, knock_off_chip, rounded_box, solid_from_rings
from model_kit.surface import Scan, Surface, SurfaceGraph

GAME = "showcase"
TEXTURE_SIZE = 2048
SCANS = {
    "wood": Scan(
        "rough_wood",
        "4k",
        0.5,
        "b0b9543d7cc6538f437b6235f612e6a83519e47f1a5c038e8e3224e97a2ba66a",
        "1089a8cfb0e363035d2b55c33df799497170ca14b8355be86cf6181fa4c19375",
    ),
    "rust": Scan(
        "rust_coarse_01",
        "2k",
        0.6,
        "850d973617b37316139dd4dbbfacedff7e4c79a55523d1e8665079f4385595c5",
        "1b6c114ee36c89bf9cf86f4e55028346c59e5e6a0e8b0351c3a5b788278ac393",
    ),
}

WOOD, IRON = 0, 1
HEIGHT = 0.90
MIDDLE = HEIGHT / 2
STAVE_COUNT = 19
CHIPPED_STAVE_COUNT = 7
LID_BOARD_COUNT = 6
LID_CENTER_Z = HEIGHT - 0.047
LID_TOP_Z = HEIGHT - 0.037
RIVET_TURNS = (0.012, 0.030)  # from the start of the hoop, as a share of one turn
LAP_END_TURN = 0.042  # the hoop's two ends lie over each other up to here


@dataclass(frozen=True)
class Hoop:
    center_z: float
    width: float
    lap_angle: float  # where its two ends meet

    def angle_at(self, turn):
        return self.lap_angle + turn * 2.0 * math.pi


HOOPS = (
    Hoop(0.058, 0.046, -1.90),
    Hoop(0.165, 0.040, -1.30),
    Hoop(0.290, 0.040, -2.30),
    Hoop(0.610, 0.040, -1.75),
    Hoop(0.735, 0.040, -1.15),
    Hoop(0.858, 0.046, -2.05),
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
        places = np.stack([angle_between(angle, center_angle) * radius, points[:, 2] * 1.02, distance], axis=1)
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
    widths = random.uniform(0.8, 1.25, STAVE_COUNT)
    edges = np.r_[0.0, np.cumsum(widths)] * 2.0 * math.pi / widths.sum() + 0.2
    solids = []
    for start, end in zip(edges[:-1], edges[1:], strict=True):
        lift = random.normal(0.0, 0.0019)
        top = HEIGHT + random.normal(0.0, 0.0035)

        def ring(t, start=start, end=end, lift=lift, top=top):
            """Beveled on the outside only, so that a groove runs between two staves."""
            radius = float(belly_radius(t * top)) + lift
            gap, bevel = 0.0016 / radius, 0.0045 / radius
            left = [(gap / 8, 0.020), (gap / 8, 0.007), (gap, 0.0028), (bevel, 0.0)]
            face = [start + bevel + (end - start - 2.0 * bevel) * step / 7.0 for step in range(1, 7)]
            profile = [(start + angle, depth) for angle, depth in left]
            profile += [(angle, 0.0) for angle in face]
            profile += [(end - angle, depth) for angle, depth in reversed(left)]
            return [on_circle(radius - depth, angle, t * top) for angle, depth in profile]

        solids.append(solid_from_rings(ring, 60))
    for index in random.choice(STAVE_COUNT, CHIPPED_STAVE_COUNT, replace=False):
        angle = random.uniform(edges[index], edges[index + 1])
        place = on_circle(float(belly_radius(HEIGHT)) + 0.004, angle, HEIGHT + 0.006)
        knock_off_chip(solids[index], place, random.uniform(0.010, 0.022), random)

    def is_unseen(places):
        return (places[:, 2] < -0.0085) & (places[:, 1] < 0.835)

    centers = (edges[:-1] + edges[1:]) / 2.0
    return [
        Part(solid, WOOD, around_belly(center), 0.0016, 1100, is_unseen)
        for solid, center in zip(solids, centers, strict=True)
    ]


def make_lid(random):
    radius = float(belly_radius(HEIGHT - 0.045)) - 0.012
    edges = np.r_[0.0, np.cumsum(random.uniform(0.8, 1.3, LID_BOARD_COUNT))]
    edges = edges / edges[-1] * 2.0 * radius - radius
    parts = []
    for start, end in zip(edges[:-1], edges[1:], strict=True):
        center_y = (start + end) / 2.0
        board = disc((0.0, 0.0, LID_CENTER_Z), radius, 0.02)
        combine(board, rounded_box((0.0, center_y, LID_CENTER_Z), (1.0, end - start - 0.0022, 1.0), 0.003), "INTERSECT")
        parts.append(Part(board, WOOD, on_lid(center_y), 0.0016, 700, lambda places: places[:, 2] < -0.010))
    return parts


def make_hoop(hoop):
    profile = (
        (-0.5, 0.0004),
        (-0.5, 0.0034),
        (-0.42, 0.0043),
        (0.0, 0.0046),
        (0.42, 0.0043),
        (0.5, 0.0034),
        (0.5, 0.0004),
    )

    def ring(t):
        angle = hoop.angle_at(t)
        wobble = 0.0011 * math.sin(3.0 * angle + hoop.center_z * 40.0)
        lap = 0.0030 if t < LAP_END_TURN else 0.0
        points = []
        for up, thickness in profile:
            z = hoop.center_z + up * hoop.width + wobble
            radius = float(belly_radius(z)) + 0.0008 + thickness + (lap if thickness > 0.001 else 0.0)
            points.append(on_circle(radius, angle, z))
        return points

    band = solid_from_rings(ring, 480, is_loop=True)
    for turn in RIVET_TURNS:
        angle = hoop.angle_at(turn)
        center = on_circle(float(belly_radius(hoop.center_z)) + 0.0080, angle, hoop.center_z)
        combine(band, ellipsoid(center, (0.0052, 0.0095, 0.0095), angle), "UNION")
    length = 2.0 * math.pi * float(belly_radius(hoop.center_z))
    return Part(band, IRON, around_belly(0.0, 0.0008), 0.0011, 3000, lambda places: places[:, 2] < 0.0010, (length, 3))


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
        up = points[near, 2] - hoop.center_z
        radius = float(belly_radius(hoop.center_z))
        height[near] = up / (hoop.width / 2.0)
        for turn in RIVET_TURNS:
            around = angle_between(angle[near], hoop.angle_at(turn)) * radius
            rivet[near] = np.minimum(rivet[near], np.hypot(around, up))
        for turn in (0.0, LAP_END_TURN):
            lap[near] = np.minimum(lap[near], np.abs(angle_between(angle[near], hoop.angle_at(turn))) * radius)
    return HoopPlaces(height, rivet, lap)


def round_worn_edges(sculpt, original, wood):
    sculpt.smooth(4, 0.6)
    edges = smooth_step(-sculpt.hollow(sculpt.normals(), 8), 0.00015, 0.0010)
    wear = smooth_step(noise(original, 0.07, 3, seed=1), -0.3, 0.4)
    sculpt.smooth(10, 0.5 * wood * (0.12 + 0.88 * wear * edges))
    sculpt.smooth(5, 0.6 * (1.0 - wood))


def wood_relief(sculpt, original, scan):
    """Heights in meters, how weathered the wood is, and where it is cracked."""
    places, z = sculpt.places, original[:, 2]
    weathered = smooth_step(noise(places, (0.05, 0.35, 1.0), 3, seed=2), -0.5, 0.3)
    grain = noise(places, (0.0032, 0.11, 1.0), 3, 0.6, ridged=True, seed=3)
    crack_lines = np.abs(noise(places, (0.022, 0.55, 1.0), 3, 0.45, seed=4))
    near_end = 0.7 * np.maximum(smooth_step(z, 0.10, 0.0), smooth_step(z, 0.70, 0.9))
    cracks = smooth_step(crack_lines - 0.020 * (0.35 + near_end), 0.012, -0.006)
    cracks *= smooth_step(noise(places, (0.05, 0.30, 1.0), 2, seed=5), 0.12 - 0.5 * near_end, 0.45 - 0.5 * near_end)
    heights = 0.0021 * scan.sample(places[:, 0], places[:, 1]) * (0.45 + 0.55 * weathered)
    heights -= 0.0005 * grain * weathered + 0.0050 * cracks
    heights += 0.0009 * noise(places, (0.05, 0.22, 1.0), 3, seed=6)
    heights -= 0.0011 * smooth_step(noise(places, (0.012, 0.05, 1.0), 3, seed=7), 0.50, 0.62)  # splinters
    return heights, weathered, cracks


def iron_relief(sculpt, original, scan, hoops):
    """Heights in meters and how rusty the iron is: rust starts at edges, rivets and the lap."""
    seeds = 0.62 * smooth_step(np.abs(hoops.height), 0.35, 1.05)
    seeds += 0.30 * smooth_step(-hoops.height, -0.2, 1.0)
    seeds += 0.75 * smooth_step(np.abs(hoops.rivet_distance - 0.0105), 0.010, 0.0)
    seeds += 0.60 * smooth_step(hoops.lap_distance, 0.022, 0.0)
    spread = 0.75 * noise(original, 0.10, 3, 0.55, seed=8) + 0.70 * noise(original, 0.013, 5, 0.75, seed=9)
    rust = smooth_step(seeds + spread, 0.18, 0.62)
    heights = 0.0007 * noise(original, 0.028, 2, seed=10)
    heights += 0.00045 * scan.sample(sculpt.places[:, 0], sculpt.places[:, 1])
    heights -= 0.0006 * rust * smooth_step(noise(original, 0.0055, 3, 0.6, seed=11), 0.05, 0.5)  # pits
    heights += 0.0004 * rust * noise(original, 0.004, 2, seed=12)
    heights -= 0.0012 * smooth_step(noise(original, 0.018, 2, seed=13), 0.5, 0.68)  # dents
    return heights, rust


def water_marks(original, places):
    """Dark damp under and on the hoops, and the rust that runs down from them."""
    angle, z = np.arctan2(original[:, 1], original[:, 0]), original[:, 2]
    zero = np.zeros(len(original))
    damp, rust_run = zero.copy(), zero.copy()
    streaks = smooth_step(noise(np.stack([angle * 0.33, z, zero], 1), (0.0045, 0.10, 1.0), 3, seed=22), -0.5, 0.35)
    for hoop in HOOPS:
        below = hoop.center_z - hoop.width / 2.0 - z
        above = z - hoop.center_z - hoop.width / 2.0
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
    return damp * (0.35 + 0.65 * smooth_step(fibers, -0.2, 0.4)), rust_run


def make_sculpt(scans):
    random = np.random.default_rng(5)
    sculpt = Sculpt([*make_staves(random), *make_lid(random), *map(make_hoop, HOOPS)], random)
    original = sculpt.points.copy()
    z = original[:, 2]
    is_iron = sculpt.material == IRON
    iron = is_iron.astype(np.float64)
    wood = 1.0 - iron
    hoops = find_hoop_places(original, is_iron)

    round_worn_edges(sculpt, original, wood)
    wood_heights, weathered, cracks = wood_relief(sculpt, original, scans["wood"].height_map())
    iron_heights, rust = iron_relief(sculpt, original, scans["rust"].height_map(), hoops)
    sculpt.displace(sculpt.normals(), wood * wood_heights + iron * iron_heights)
    sculpt.finish()

    normals = sculpt.normals()
    occlusion = sculpt.ambient_occlusion(0.12)
    crevices = smooth_step(sculpt.hollow(normals, 30), 0.0002, 0.0022)
    damp, rust_run = water_marks(original, sculpt.places)
    from_middle = smooth_step(np.hypot(original[:, 0], original[:, 1]), 0.30, 0.338)
    foot = z + 0.10 * noise(original, (0.05, 0.05, 0.25), 3, seed=15)
    part_count = len(sculpt.parts)
    sculpt.paint_masks(
        {
            "occlusion": occlusion,
            "iron": iron,
            "rust": rust * iron,
            "edges": smooth_step(-sculpt.blur(sculpt.hollow(normals, 10), 2), 0.0002, 0.0011),
            "grime": np.clip(smooth_step(occlusion, 0.85, 0.35) * 0.8 + crevices * 0.5, 0.0, 1.0),
            "wet_foot": smooth_step(foot, 0.20, -0.04),
            "damp": damp * wood,
            "rust_run": rust_run * wood,
            "cracks": cracks * wood,
            "handled": smooth_step(noise(original, 0.13, 3, seed=16) + 0.3 * from_middle, 0.05, 0.5) * wood,
            "weathered": weathered,
            "faded_board": random.uniform(0.0, 1.0, part_count)[sculpt.part_index],
            "dark_board": random.uniform(0.0, 1.0, part_count)[sculpt.part_index],
            "dark_rust": smooth_step(noise(original, 0.02, 4, 0.7, seed=23), -0.3, 0.3),
            "dust": smooth_step(z + 0.03 * noise(original, 0.03, 3, seed=24), 0.075, 0.0) * wood,
        }
    )
    return sculpt


def wood_color(graph, scan, grain):
    mix, mask = graph.mix, graph.mask
    scanned = graph.scan(scan.color, scan.size_m)
    wide_grain = graph.noise(60.0, 3.0, (1.0, 0.05, 1.0))
    color = mix(scanned, (0.40, 0.215, 0.095, 1.0), 0.62, "OVERLAY")
    color = mix(color, (0.235, 0.125, 0.058, 1.0), 0.38)
    color = mix(color, color.adjust(0.70, 1.75), mask("faded_board"))
    color = mix(color, color.adjust(1.25, 0.62, 0.488), mask("dark_board") * 0.75)
    color = mix(color, scanned.adjust(0.55, 1.25), mask("weathered") * 0.38)
    fine_tone = mix((0.30, 0.30, 0.30, 1.0), (0.70, 0.70, 0.70, 1.0), grain.remap(0.3, 0.7))
    wide_tone = mix((0.36, 0.34, 0.32, 1.0), (0.64, 0.64, 0.64, 1.0), wide_grain.remap(0.3, 0.7))
    color = mix(color, fine_tone, 0.40, "OVERLAY")
    color = mix(color, wide_tone, 0.45, "OVERLAY")
    color = mix(color, (0.50, 0.345, 0.20, 1.0), mask("edges") * 0.42)
    color = mix(color, color.adjust(1.1, 0.62), mask("handled") * 0.35)
    color = mix(color, (0.018, 0.012, 0.008, 1.0), mask("cracks") * 0.85)
    color = mix(color, (0.030, 0.019, 0.013, 1.0), mask("damp") * 0.80)
    rust_streaks = graph.noise(90.0, 3.0, (1.0, 0.12, 1.0)).remap(0.25, 0.55)
    color = mix(color, (0.135, 0.047, 0.014, 1.0), mask("rust_run") * rust_streaks * 0.92)
    color = mix(color, (0.045, 0.035, 0.024, 1.0), mask("wet_foot") * 0.78)
    dust_specks = graph.noise(150.0, 4.0).remap(0.38, 0.6)
    return mix(color, (0.16, 0.125, 0.085, 1.0), mask("dust") * dust_specks * 0.6)


def iron_color(graph, scan, fine, bare):
    mix, mask = graph.mix, graph.mask
    tone = graph.noise(38.0, 4.0).remap(0.35, 0.65)
    iron = mix((0.052, 0.049, 0.047, 1.0), (0.105, 0.098, 0.092, 1.0), tone)
    rust = graph.scan(scan.color, scan.size_m).adjust(1.0, 0.80)
    rust = mix(rust, (0.20, 0.070, 0.022, 1.0), fine.remap(0.42, 0.66) * 0.65)
    rust = mix(rust, (0.050, 0.024, 0.015, 1.0), mask("dark_rust") * 0.72)
    rust = mix(rust, (0.30, 0.125, 0.035, 1.0), graph.noise(260.0, 4.0).remap(0.56, 0.70) * 0.55)
    color = mix(iron, rust, (mask("rust") * (fine * 0.7 + 0.55)).remap(0.30, 0.62))
    return mix(color, (0.36, 0.345, 0.33, 1.0), bare * 0.75)


def make_surface(sculpt, scans):
    graph = SurfaceGraph(sculpt)
    mix, mask = graph.mix, graph.mask
    iron, rust = mask("iron"), mask("rust")
    wood = 1.0 - iron
    grain = graph.noise(260.0, 4.0, (1.0, 0.035, 1.0))
    fine = graph.noise(420.0, 4.0)
    bare = mask("edges") * (1.0 - rust * 0.55)

    color = mix(wood_color(graph, scans["wood"], grain), iron_color(graph, scans["rust"], fine, bare), iron)
    color = mix(color, (0.026, 0.020, 0.015, 1.0), mask("grime") * 0.72)

    normal = graph.bump(graph.scan(scans["wood"].height, scans["wood"].size_m), 0.012, wood * 0.8)
    normal = graph.bump(grain, 0.0014, wood * 0.75, normal)
    normal = graph.bump(fine, 0.0009, iron * 0.9, normal)

    wood_roughness = 0.80 - mask("handled") * 0.22 + grain.remap(0.3, 0.7) * 0.10
    iron_roughness = rust * 0.42 + 0.46 + fine * 0.10
    roughness = graph.gray(mix(wood_roughness, iron_roughness, iron))
    metallic = iron * (1.0 - rust * 0.95) * (bare * 0.25 + 0.75)
    return graph, Surface(color, normal, mask("occlusion"), roughness, metallic)
