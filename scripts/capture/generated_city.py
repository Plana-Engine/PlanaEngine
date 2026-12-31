"""Makes the city that city_benchmark.py drives through: 4 km x 4 km from a seed, the same files every time.

It is not a level of a game: gray enough to need no artist, heavy enough to show what a large level costs.
"""

import json
import math
import shutil
import sys
from pathlib import Path

import numpy as np
from PIL import Image

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, str(REPO_ROOT / "scripts" / "content"))
from gltf_mesh import GltfWriter, Part, join  # noqa: E402
from scene_files import write_scene  # noqa: E402

SHOWCASE = REPO_ROOT / "samples" / "showcase" / "content"
BORROWED = (
    "behaviors",
    "materials/library",
    "models/boulder_01",
    "models/concrete_road_barrier_02",
    "models/covered_car",
    "models/marsh_showcase",
    "models/steel_barrel",
)

SIZE_M = 4000.0
BLOCK_M = 200.0
BLOCKS = int(SIZE_M / BLOCK_M)
ROAD_WIDTH_M = 14.0
TERRAIN_CELL_M = 2.0
TERRAIN_CORNERS = 2049
FACADES = 40
FACADE_PIXELS = 2048
BAY_M, FLOOR_M = 3.2, 3.6
DRIVE_MPS = 70.0
DRIVE_HEIGHT_M = 3.0
CORNER_M = 40.0


class Ground:
    """Low hills, in meters by the place on the map."""

    def __init__(self, seed):
        self.waves = [
            (size_m, high_m, np.random.default_rng([seed, number]).random((40, 40)))
            for number, (size_m, high_m) in enumerate(((900.0, 34.0), (350.0, 9.0), (120.0, 1.2)))
        ]

    def height_m(self, x_m, z_m):
        total = np.zeros(np.broadcast(x_m, z_m).shape)
        for size_m, high_m, corners in self.waves:
            across, along = (np.asarray(x_m) + 2100.0) / size_m, (np.asarray(z_m) + 2100.0) / size_m
            column, row = across.astype(int), along.astype(int)
            right, down = across - column, along - row
            right, down = right * right * (3 - 2 * right), down * down * (3 - 2 * down)
            top = corners[row, column] * (1 - right) + corners[row, column + 1] * right
            bottom = corners[row + 1, column] * (1 - right) + corners[row + 1, column + 1] * right
            total = total + high_m * (top * (1 - down) + bottom * down)
        return total

    def at(self, x_m, z_m):
        return round(float(self.height_m(x_m, z_m)), 3)


def box(low, high):
    """Its pictures repeat every meter."""
    low, high = np.array(low, float), np.array(high, float)
    parts = []
    for axis in range(3):
        across, up = (axis + 1) % 3, (axis + 2) % 3
        for side in (0, 1):
            corners = np.zeros((4, 3))
            corners[:, axis] = (low, high)[side][axis]
            corners[:, across] = [low[across], high[across], high[across], low[across]]
            corners[:, up] = [low[up], low[up], high[up], high[up]]
            normals = np.zeros((4, 3))
            normals[:, axis] = side * 2 - 1
            triangles = np.array([[0, 1, 2], [0, 2, 3]] if side else [[0, 2, 1], [0, 3, 2]])
            wide = corners[:, (0 if axis == 2 else 2 if axis == 0 else 0)]
            tall = corners[:, 2 if axis == 1 else 1]
            parts.append(Part(corners, normals, np.stack([wide, -tall], -1), triangles))
    return parts


def ball(center, radius_m, random, rings=9, sides=14):
    """A lumpy one, for the crown of a tree."""
    down, around = np.meshgrid(np.linspace(0, math.pi, rings), np.linspace(0, math.tau, sides + 1), indexing="ij")
    normals = np.stack([np.sin(down) * np.cos(around), np.cos(down), np.sin(down) * np.sin(around)], -1)
    lumps = 1 + 0.22 * random.random(down.shape)
    lumps[:, -1] = lumps[:, 0]
    lumps[[0, -1]] = 1.1
    first = np.arange((rings - 1) * (sides + 1)).reshape(rings - 1, sides + 1)[:, :-1].ravel()
    below = first + sides + 1
    triangles = np.concatenate([np.stack([first, first + 1, below + 1], -1), np.stack([first, below + 1, below], -1)])
    positions = np.array(center) + normals * (lumps * radius_m)[..., None]
    uvs = np.stack([around, down], -1)
    return Part(positions.reshape(-1, 3), normals.reshape(-1, 3), uvs.reshape(-1, 2), triangles)


def wall_with_windows(width_m, floors, out, along):
    """One side of a building around the origin: each window sits in a hole of its own."""
    bays = round(width_m / BAY_M)
    bay_m, deep_m = width_m / bays, 0.25
    out, along = np.array(out, float), np.array(along, float)
    up = np.array([0.0, 1.0, 0.0])
    x0, x1, y0, y1 = 0.18 * bay_m, 0.82 * bay_m, 0.25 * FLOOR_M, 0.85 * FLOOR_M
    front = [(0, 0), (bay_m, 0), (bay_m, FLOOR_M), (0, FLOOR_M), (x0, y0), (x1, y0), (x1, y1), (x0, y1)]
    flat = [(x, y, 0.0) for x, y in front]
    hole = [(x, y, -deep_m) for x, y in front[4:]]
    faces = [(flat[a], flat[b], flat[b + 4], flat[a + 4], (0, 0, 1)) for a, b in ((0, 1), (1, 2), (2, 3), (3, 0))]
    turned = [(0, 1, 0), (-1, 0, 0), (0, -1, 0), (1, 0, 0)]
    faces += [(flat[4 + a], flat[4 + (a + 1) % 4], hole[(a + 1) % 4], hole[a], turned[a]) for a in range(4)]
    faces.append((*hole, (0, 0, 1)))
    corners = np.array([face[:4] for face in faces], float).reshape(-1, 3)
    normals = np.repeat(np.array([face[4] for face in faces], float), 4, 0)
    quads = np.arange(len(faces))[:, None] * 4
    triangles = np.concatenate([quads + [0, 1, 2], quads + [0, 2, 3]])
    bay, floor = np.meshgrid(np.arange(bays), np.arange(floors))
    places = np.stack([bay.ravel() * bay_m, floor.ravel() * FLOOR_M, np.zeros(bay.size)], -1)
    local = (corners[None] + places[:, None]).reshape(-1, 3)
    axes = np.stack([along, up, out])
    first = np.arange(len(places))[:, None, None] * len(corners)
    return Part(
        (local - [width_m / 2, 0, 0]) @ axes,
        np.tile(normals @ axes, (len(places), 1)),
        # The picture shows four bays and four floors.
        np.stack([local[:, 0] / bay_m, -local[:, 1] / FLOOR_M], -1) / 4,
        (triangles[None] + first).reshape(-1, 3),
    )


def building(width_m, depth_m, floors):
    sides = [
        (width_m, depth_m, (0, 0, 1), (1, 0, 0)),
        (width_m, depth_m, (0, 0, -1), (-1, 0, 0)),
        (depth_m, width_m, (1, 0, 0), (0, 0, -1)),
        (depth_m, width_m, (-1, 0, 0), (0, 0, 1)),
    ]
    parts = []
    for wide_m, away_m, out, along in sides:
        wall = wall_with_windows(wide_m, floors, out, along)
        wall.positions += np.array(out) * away_m / 2
        parts.append(wall)
    high_m = floors * FLOOR_M
    half = np.array([width_m / 2, 0, depth_m / 2])
    parts += box(-half + [0, high_m - 0.3, 0], half + [0, high_m, 0])
    parts += box(-half - [0, 4, 0], half)
    return join(parts)


def waves(random, pixels, cells):
    small = Image.fromarray((random.random((cells, cells)) * 255).astype(np.uint8))
    return np.asarray(small.resize((pixels, pixels), Image.Resampling.BICUBIC), float) / 255


def write_facade_pictures(folder, number, seed):
    """Of four bays and four floors, for each kind of building its own."""
    random = np.random.default_rng([seed, 100, number])
    size = FACADE_PIXELS
    along, up = np.meshgrid((np.arange(size) + 0.5) / size * 4 % 1, (np.arange(size) + 0.5) / size * 4 % 1)
    window = (abs(along - 0.5) < 0.32) & (abs(1 - up - 0.55) < 0.3)
    stains = 0.6 * waves(random, size, 12) + 0.4 * waves(random, size, 90)
    grain = random.random((size, size))
    joint = (up * 24 % 1 < 0.07) | ((along * 9 + (up * 24).astype(int) % 2 / 2) % 1 < 0.04)
    color = np.array([random.uniform(0.35, 0.8), random.uniform(0.3, 0.65), random.uniform(0.25, 0.6)])
    wall = (0.62 + 0.3 * stains + 0.12 * grain) * np.where(joint, 0.7, 1.0)
    albedo = np.where(window[..., None], [0.05, 0.07, 0.09], wall[..., None] * color)
    high = np.where(joint, 0.0, 0.7 + 0.3 * grain) * ~window
    slope_down, slope_right = np.gradient(high)
    normal = np.stack([-slope_right, slope_down, np.ones_like(high)], -1)
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
    rough = np.where(window, 0.08, 0.7 + 0.25 * stains)
    orm = np.stack([np.where(joint, 0.75, 1.0), rough, np.zeros_like(rough)], -1)
    names = [f"facade_{number}_{kind}.jpg" for kind in ("color", "normal", "orm")]
    for name, picture in zip(names, (albedo, normal * 0.5 + 0.5, orm), strict=True):
        Image.fromarray(np.round(picture.clip(0, 1) * 255).astype(np.uint8)).save(folder / name, quality=92)
    return names


def write_buildings(folder, seed):
    """[(width, depth, height)] of the models building_0, building_1 and so on."""
    folder.mkdir(parents=True)
    random = np.random.default_rng([seed, 1])
    sizes = []
    for number in range(FACADES):
        width_m, depth_m = random.uniform(22, 34, 2)
        floors = int(random.integers(4, 12) if number % 5 else random.integers(18, 40))
        writer = GltfWriter("PlanaEngine generated_city.py")
        writer.add_material("facade", *write_facade_pictures(folder, number, seed))
        writer.add_mesh("building", building(width_m, depth_m, floors))
        writer.write(folder / f"building_{number}.gltf")
        sizes.append((width_m, depth_m, floors * FLOOR_M))
    return sizes


def write_props(folder, seed):
    folder.mkdir(parents=True)
    colors = {
        "metal": ((70, 74, 78), 0.45, 0.9),
        "bark": ((82, 62, 46), 0.95, 0.0),
        "leaves": ((58, 92, 38), 0.85, 0.0),
        "dry_leaves": ((128, 104, 44), 0.85, 0.0),
        "paint": ((176, 52, 38), 0.5, 0.0),
        "wood": ((134, 96, 62), 0.8, 0.0),
    }
    for name, (color, roughness, metallic) in colors.items():
        orm = (255, round(roughness * 255), round(metallic * 255))
        for kind, value in (("color", color), ("normal", (128, 128, 255)), ("orm", orm)):
            Image.new("RGB", (64, 64), value).save(folder / f"{name}_{kind}.png")

    def write(name, parts):
        writer = GltfWriter("PlanaEngine generated_city.py")
        for material in dict.fromkeys(material for material, _ in parts):
            writer.add_material(material, *(f"{material}_{kind}.png" for kind in ("color", "normal", "orm")))
            of_material = [part for used, part in parts if used == material]
            joined = join([piece for part in of_material for piece in (part if isinstance(part, list) else [part])])
            joined.material = len(writer.document["materials"]) - 1
            writer.add_mesh(material, joined)
        # One mesh with a part for each material.
        primitives = [mesh["primitives"][0] for mesh in writer.document["meshes"]]
        writer.document["meshes"] = [{"name": name, "primitives": primitives}]
        writer.document["nodes"] = [{"mesh": 0, "name": name}]
        writer.document["scenes"] = [{"nodes": [0]}]
        writer.write(folder / f"{name}.gltf")

    random = np.random.default_rng([seed, 2])
    for number in range(4):
        leaves = "dry_leaves" if number == 3 else "leaves"
        high_m = 4.5 + number
        crown = [
            ball(
                (*random.uniform(-1.1, 1.1, 1), high_m + random.uniform(-1, 1.2), *random.uniform(-1.1, 1.1, 1)),
                1.7,
                random,
            )
            for _ in range(7)
        ]
        trunk = box((-0.16, -0.5, -0.16), (0.16, high_m, 0.16))
        write(f"tree_{number}", [("bark", trunk), *((leaves, part) for part in crown)])
    write("lamp_post", [("metal", box((-0.07, -0.5, -0.07), (0.07, 7, 0.07)) + box((-0.05, 6.9, -0.05), (0.05, 7, 2)))])
    planks = [box((-0.9, 0.42, z), (0.9, 0.46, z + 0.11)) for z in (0, 0.13, 0.26, 0.39)]
    legs = [box((x, -0.3, 0), (x + 0.06, 0.42, 0.5)) for x in (-0.8, 0.74)]
    write("bench", [*(("wood", plank) for plank in planks), *(("metal", leg) for leg in legs)])
    lid = box((-0.36, 0.95, -0.36), (0.36, 1.02, 0.36))
    write("bin", [("metal", box((-0.32, -0.2, -0.32), (0.32, 0.95, 0.32))), ("paint", lid)])
    caps = box((-0.2, 0.55, -0.08), (0.2, 0.7, 0.08)) + box((-0.08, 0.55, -0.2), (0.08, 0.7, 0.2))
    write("hydrant", [("paint", box((-0.13, -0.2, -0.13), (0.13, 0.85, 0.13)) + caps)])
    fan = box((-0.7, 1.0, -0.7), (0.7, 1.15, 0.7))
    write("roof_unit", [("metal", box((-1, 0, -1), (1, 1.0, 1))), ("paint", fan)])
    write(
        "sign",
        [("metal", box((-0.03, -0.3, -0.03), (0.03, 2.6, 0.03))), ("paint", box((-0.35, 2, 0.03), (0.35, 2.6, 0.06)))],
    )
    rails = box((-1.4, 0.85, -0.03), (1.4, 0.92, 0.03)) + box((-1.4, 0.4, -0.03), (1.4, 0.45, 0.03))
    posts = [part for x in (-1.4, -0.7, 0, 0.7, 1.34) for part in box((x, -0.3, -0.03), (x + 0.06, 0.92, 0.03))]
    write("fence", [("metal", rails + posts)])


def write_terrain(content, ground):
    side = (np.arange(TERRAIN_CORNERS) - TERRAIN_CORNERS // 2) * TERRAIN_CELL_M
    x_m, z_m = np.meshgrid(side, side)
    heights = ground.height_m(x_m, z_m)
    lowest, highest = float(heights.min()) - 1, float(heights.max()) + 1
    folder = content / "terrains"
    folder.mkdir(parents=True)
    scaled = np.round((heights - lowest) / (highest - lowest) * 65535).astype(np.uint16)
    Image.fromarray(scaled).save(folder / "city.terrain.heights.png")
    grass = np.clip(ground.height_m(z_m * 0.7, x_m * 0.7) / 20 - 0.4, 0, 1)
    layers = np.stack([grass, 1 - grass, np.zeros_like(grass), np.zeros_like(grass)], -1)
    Image.fromarray(np.round(layers * 255).astype(np.uint8), "RGBA").save(folder / "city.terrain.layers.png")
    lines = [index * BLOCK_M - SIZE_M / 2 for index in range(BLOCKS + 1)]
    asphalt = {"material_asset_path": "game://materials/library/asphalt/clean.material.json", "width_m": ROAD_WIDTH_M}
    roads = [
        {**asphalt, "points": [{"position_xz_m": [at, line] if across else [line, at]} for at in lines]}
        for across in (True, False)
        for line in lines
    ]
    materials = "game://models/marsh_showcase/ground/ground.gltf/mat_"
    description = {
        "cell_size_m": TERRAIN_CELL_M,
        "lowest_m": lowest,
        "highest_m": highest,
        "layers": [{"material_asset_path": materials + "0"}, {"material_asset_path": materials + "1"}],
        "roads": roads,
    }
    (folder / "city.terrain.json").write_text(json.dumps(description), encoding="utf-8")


def drive_path():
    """[(x, z)] a few meters apart, for 33 minutes: along every street from west to east and back, then along those that
    cross them."""
    end = SIZE_M / 2 - BLOCK_M
    lines = np.arange(-end, end + 1, BLOCK_M)
    turns = [
        (side * end, line) for number, line in enumerate(lines) for side in ((-1, 1) if number % 2 == 0 else (1, -1))
    ]
    west_to_east = turns[-1][0] > 0
    crossing = lines[::-1] if west_to_east else lines
    turns += [
        (line, side * end) for number, line in enumerate(crossing) for side in ((1, -1) if number % 2 == 0 else (-1, 1))
    ][1:]
    points = [np.array(turns[0])]
    for before, corner, after in zip(turns, turns[1:], turns[2:], strict=False):
        before, corner, after = np.array(before), np.array(corner), np.array(after)
        into = (corner - before) / np.linalg.norm(corner - before)
        out = (after - corner) / np.linalg.norm(after - corner)
        start, stop = corner - into * CORNER_M, corner + out * CORNER_M
        steps = max(int(np.linalg.norm(start - points[-1]) / 20), 1)
        points += [points[-1] + (start - points[-1]) * step / steps for step in range(1, steps + 1)]
        middle = start + out * CORNER_M
        for angle in np.linspace(0, math.pi / 2, 13)[1:]:
            points.append(middle + into * CORNER_M * math.sin(angle) - out * CORNER_M * math.cos(angle))
        points[-1] = stop
    return np.array(points)


def write_drive(content, ground):
    path = drive_path()
    lengths_m = np.linalg.norm(np.diff(path, axis=0), axis=1)
    times_sec = np.concatenate([[0], np.cumsum(lengths_m)]) / DRIVE_MPS
    # Over the hills as a car's springs would have it.
    heights = ground.height_m(path[:, 0], path[:, 1])
    heights = np.convolve(np.pad(heights, 2, "edge"), np.ones(5) / 5, "valid") + DRIVE_HEIGHT_M
    ahead = np.gradient(path, axis=0)
    yaws_deg = np.degrees(np.arctan2(-ahead[:, 0], -ahead[:, 1]))
    keys = [
        {
            "time_sec": round(float(times_sec[at]), 4),
            "position": [round(float(path[at, 0]), 3), round(float(heights[at]), 3), round(float(path[at, 1]), 3)],
            "rotation": [-2.0, round(float(yaws_deg[at]), 3), 0.0],
            "fov_y_deg": 60.0,
        }
        for at in range(len(path))
    ]
    sequence = {
        "schema_version": 1,
        "lock_player_input": True,
        "tracks": [{"name": "Camera", "type": "Camera", "keys": keys}],
    }
    folder = content / "sequences"
    folder.mkdir(parents=True)
    (folder / "drive.sequence.json").write_text(json.dumps(sequence), encoding="utf-8")
    return keys[0]


class City:
    """Collects the things that stand in the scene."""

    def __init__(self, seed, ground, buildings):
        self.random = np.random.default_rng([seed, 3])
        self.ground = ground
        self.buildings = buildings
        self.entities = []

    def add(self, kind, position, yaw_deg, components, scale=1.0):
        transform = {
            "position": [round(float(value), 3) for value in position],
            "rotation": [0, round(float(yaw_deg), 1), 0],
        }
        if scale != 1.0:
            transform["scale"] = [round(float(scale), 3)] * 3
        name = f"{kind}_{len(self.entities)}"
        self.entities.append({"name": name, "components": {"Transform": transform, **components}})
        return name

    def add_prop(self, model, x_m, z_m, yaw_deg, half_extents_m, up_m=None, scale=1.0, surface="Metal"):
        collider = {"half_extents_m": half_extents_m, "local_offset_m": [0, half_extents_m[1], 0], "surface": surface}
        components = {"Mesh": {"mesh_asset_path": f"game://models/props/{model}.gltf"}, "Collider": collider}
        high_m = self.ground.at(x_m, z_m) if up_m is None else up_m
        self.add(model, (x_m, high_m, z_m), yaw_deg, components, scale)

    def add_block(self, west_m, north_m):
        random = self.random
        is_park = random.random() < 0.1
        for column in range(4):
            for row in range(4):
                x_m = west_m + 34 + column * 44 + random.uniform(-2, 2)
                z_m = north_m + 34 + row * 44 + random.uniform(-2, 2)
                if is_park:
                    self.add_grove(x_m, z_m)
                else:
                    self.add_building(x_m, z_m)
        center = (west_m + BLOCK_M / 2, north_m + BLOCK_M / 2)
        for quarter in range(4):
            self.add_sidewalk(center, quarter)
        self.add_walker(center)

    def add_grove(self, x_m, z_m):
        for _ in range(8):
            place = self.random.uniform(-18, 18, 2) + (x_m, z_m)
            size = self.random.uniform(0.8, 1.7)
            self.add_prop(
                f"tree_{self.random.integers(4)}",
                *place,
                self.random.uniform(0, 360),
                [0.2, 2.5, 0.2],
                scale=size,
                surface="Wood",
            )
        boulder = "game://models/boulder_01/boulder_01.glb"
        shape = {"shape": "Mesh", "mesh_asset_path": boulder, "surface": "Concrete"}
        self.add(
            "boulder",
            (x_m, self.ground.at(x_m, z_m), z_m),
            40,
            {"Mesh": {"mesh_asset_path": boulder}, "Collider": shape},
            1.6,
        )

    def add_building(self, x_m, z_m):
        random = self.random
        kind = int(random.integers(FACADES))
        width_m, depth_m, high_m = self.buildings[kind]
        yaw_deg = int(random.integers(2)) * 180
        tint = [round(float(value), 2) for value in random.uniform(0.75, 1.0, 3)] + [1.0]
        corners = [(x_m + sx * width_m / 2, z_m + sz * depth_m / 2) for sx in (-1, 1) for sz in (-1, 1)]
        up_m = max(self.ground.at(*corner) for corner in corners)
        components = {
            "Mesh": {"mesh_asset_path": f"game://models/buildings/building_{kind}.gltf"},
            "MaterialOverride": {"tint_color": tint},
            "Collider": {
                "half_extents_m": [width_m / 2, high_m / 2 + 2, depth_m / 2],
                "local_offset_m": [0, high_m / 2 - 2, 0],
                "surface": "Concrete",
            },
        }
        self.add("building", (x_m, up_m, z_m), yaw_deg, components)
        for _ in range(3):
            unit = (x_m + random.uniform(-0.35, 0.35) * width_m, z_m + random.uniform(-0.35, 0.35) * depth_m)
            self.add_prop("roof_unit", *unit, random.integers(4) * 90, [1, 0.6, 1], up_m + high_m)

    def add_sidewalk(self, center, quarter):
        """One of the four sides of a block, with the cars that are parked at it."""
        random = self.random
        turn = quarter * math.pi / 2
        yaw_deg = math.degrees(turn)

        def place(along_m, from_road_m):
            away_m = BLOCK_M / 2 - from_road_m
            x_m = along_m * math.cos(turn) + away_m * math.sin(turn)
            z_m = -along_m * math.sin(turn) + away_m * math.cos(turn)
            return center[0] + x_m, center[1] + z_m

        for number, along_m in enumerate(np.arange(-84, 85, 2.8)):
            spot = place(along_m, 8.6)
            if number % 12 == 4:
                self.add_lamp(*spot, yaw_deg)
            elif number % 4 == 0:
                self.add_prop(
                    f"tree_{random.integers(4)}",
                    *spot,
                    random.uniform(0, 360),
                    [0.2, 2.5, 0.2],
                    scale=random.uniform(0.7, 1.1),
                    surface="Wood",
                )
            elif number % 4 == 2:
                name, half = (
                    ("bench", [0.9, 0.23, 0.25]),
                    ("bin", [0.35, 0.5, 0.35]),
                    ("hydrant", [0.2, 0.43, 0.2]),
                    ("sign", [0.05, 1.3, 0.05]),
                )[random.integers(4)]
                self.add_prop(name, *spot, yaw_deg + 180, half)
            else:
                self.add_prop("fence", *spot, yaw_deg, [1.4, 0.46, 0.04])
        for along_m in np.arange(-78, 79, 7):
            if random.random() < 0.5:
                x_m, z_m = place(along_m, 5.6)
                car = {
                    "Mesh": {"mesh_asset_path": "game://models/covered_car/covered_car.glb/mesh_car"},
                    "MaterialOverride": {
                        "tint_color": [round(float(value), 2) for value in random.uniform(0.3, 1.0, 3)] + [1.0]
                    },
                    "Collider": {
                        "half_extents_m": [1.0, 0.75, 2.3],
                        "local_offset_m": [0, 0.75, 0],
                        "surface": "Metal",
                    },
                }
                self.add("car", (x_m, self.ground.at(x_m, z_m) + 0.05, z_m), yaw_deg + 90, car)
        for along_m in random.uniform(-80, 80, 2):
            x_m, z_m = place(along_m, 12.6)
            barrel = "game://models/steel_barrel/steel_barrel.glb"
            components = {
                "Mesh": {"mesh_asset_path": barrel},
                "Collider": {"shape": "Mesh", "mesh_asset_path": barrel, "surface": "Metal"},
                "RigidBody": {"mass_kg": 22.0},
            }
            self.add("barrel", (x_m, self.ground.at(x_m, z_m) + 0.3, z_m), 0, components)

    def add_lamp(self, x_m, z_m, yaw_deg):
        up_m = self.ground.at(x_m, z_m)
        self.add("lamp", (x_m, up_m, z_m), yaw_deg, {"Prefab": {"path": "game://prefabs/street_lamp.prefab.json"}})

    def add_walker(self, center):
        """People who walk around their block, each on a side of it."""
        for number in range(3):
            turn = number * math.pi / 2
            out = BLOCK_M / 2 - 11.4
            ends = []
            for along_m in (-70.0, 70.0):
                x_m = center[0] + along_m * math.cos(turn) + out * math.sin(turn)
                z_m = center[1] - along_m * math.sin(turn) + out * math.cos(turn)
                ends.append((x_m, self.ground.at(x_m, z_m), z_m))
            first = len(self.entities)
            for at, end in enumerate(ends):
                stop = {"ChaserPatrolPoint": {"next": f"stop_{first + 1 - at}"}}
                self.add("stop", end, 0, stop)
            body = f"walker_{len(self.entities)}"
            middle = [sum(values) / 2 for values in zip(*ends, strict=True)]
            middle[1] = self.ground.at(middle[0], middle[2]) + 0.2
            components = {
                "Prefab": {"path": "game://prefabs/walker.prefab.json"},
                "AiController": {"controlled": body},
            }
            self.add("walker", middle, 0, components)


def write_prefabs(content):
    folder = content / "prefabs"
    folder.mkdir()
    walker = json.loads((SHOWCASE / "prefabs/ai_showcase/chaser.prefab.json").read_text(encoding="utf-8"))
    walker["scene_name"] = "walker"
    components = walker["entities"][0]["components"]
    del components["FootstepSound"]
    components |= {"AiController": {}, "Behavior": {"behavior": "game://behaviors/chaser.behavior.json"}, "Chaser": {}}
    (folder / "walker.prefab.json").write_text(json.dumps(walker), encoding="utf-8")
    bulb_mesh = "engine://primitives/sphere"
    lamp = [
        {
            "name": "Lamp",
            "components": {
                "Transform": {},
                "Mesh": {"mesh_asset_path": "game://models/props/lamp_post.gltf"},
                "Collider": {"half_extents_m": [0.07, 3.5, 0.07], "local_offset_m": [0, 3.5, 0], "surface": "Metal"},
            },
        },
        {
            "name": "Bulb",
            "components": {
                "ChildOf": {"parent": "Lamp"},
                "Transform": {"position": [0, 6.8, 1.9], "scale": [0.25, 0.25, 0.25]},
                "Mesh": {"mesh_asset_path": bulb_mesh},
                "PointLight": {"color": [1, 0.76, 0.48], "intensity_lm": 9000, "range_m": 16, "source_mesh": "Bulb"},
            },
        },
    ]
    prefab = {"schema_version": 5, "scene_name": "street_lamp", "entities": lamp}
    (folder / "street_lamp.prefab.json").write_text(json.dumps(prefab), encoding="utf-8")


def fixed_entities(first_key):
    terrain = "game://terrains/city.terrain.json"
    camera = {
        "Transform": {"position": first_key["position"], "rotation": first_key["rotation"]},
        "Camera": {"is_active": True},
        "Projection": {"fov_y_deg": 60.0, "near_plane_m": 0.1, "far_plane_m": 5000.0},
        "Exposure": {"ev100": 10.5},
        "PostProcess": {"ao.enabled": True, "bloom.enabled": True, "bloom.intensity_scale": 0.04},
    }
    sun = {
        "Transform": {"rotation": [-24, 62, 0]},
        "SkyAtmosphere": {},
        "DirectionalLight": {"illuminance_lux": 20000.0, "shadow_max_distance_m": 200.0},
        "Environment": {},
    }
    land = {
        "Transform": {},
        "Mesh": {"mesh_asset_path": terrain},
        "Collider": {"shape": "Mesh", "mesh_asset_path": terrain, "surface": "Dirt"},
        "NavigationSurface": {},
    }
    drive = {
        "Transform": {},
        "SequencePlayer": {
            "sequence": "game://sequences/drive.sequence.json",
            "bindings": {"Camera": "DriveCamera"},
            "play_on_start": True,
        },
        # Without it nobody in the city walks.
        "InitialGameState": {"state": "Playing"},
    }
    entities = {"DriveCamera": camera, "Sun": sun, "Land": land, "Drive": drive}
    return [{"name": name, "components": components} for name, components in entities.items()]


def write_city(content, seed):
    """Writes the content folder of a game whose only scene is the city; returns how many still things stand in it."""
    if content.exists():
        shutil.rmtree(content)
    for name in BORROWED:
        shutil.copytree(SHOWCASE / name, content / name)
    ground = Ground(seed)
    write_terrain(content, ground)
    first_key = write_drive(content, ground)
    write_props(content / "models/props", seed)
    write_prefabs(content)
    city = City(seed, ground, write_buildings(content / "models/buildings", seed))
    for column in range(BLOCKS):
        for row in range(BLOCKS):
            city.add_block(column * BLOCK_M - SIZE_M / 2, row * BLOCK_M - SIZE_M / 2)
    write_scene(content / "scenes/city.scene.json", "city", fixed_entities(first_key) + city.entities)
    moving = ("barrel", "walker", "stop")
    return sum(not entity["name"].startswith(moving) for entity in city.entities)
