#!/usr/bin/env python3
"""Downloads CC0 scanned models and materials (2K) and builds the city alley level, by day and by night, from them:
the scene for judging the renderer on a picture close to a real game.

    python scripts/content/fetch_city_alley.py  # needs cargo, Pillow and numpy
    python scripts/content/fetch_city_alley.py --scenes-only  # after a layout edit: writes only the two scenes
    python scripts/capture/lookdev_capture.py --label alley --presets day,night \\
        --scene-dir engine://local/scenes/city_alley
    target/release/plana --editor --maximized \\
        --scene engine://local/scenes/city_alley/lookdev_day.scene.json

Its cameras are Shot_Wide (active in the scene), Shot_Behind, Shot_Medium, Shot_Wall and Shot_Ground. Puddles mirror the
alley only with reflections, which are off by default: add --patch render
'{"ScreenReflection.Quality":"High"}' to the capture command.

Output, all of it gitignored (AGENTS.md rule `local-only-content`):
  downloads/city_alley/                       the downloaded files, checked against their sha256 and reused
  engine/content/local/models/<asset>/        README.md and glTF of one model, and city_alley_kit/ (city_alley_kit.py)
  engine/content/local/skies/<name>/          README.md of the sky
  engine/content/local/textures/city_alley/   how wet the road is, by day and by night, and its stains
                                              (city_alley_stains.py)
  engine/content/local/scenes/city_alley/     lookdev_day.scene.json, lookdev_night.scene.json
  engine/content/cooked/                      keys engine://models/<asset>, engine://skies/<name> and
                                              engine://textures/city_alley/<name>

Every asset comes from Poly Haven, which publishes under CC0 1.0. city_alley_models.json pins the models' files.
"""

import argparse
import json
import math
import os
import pathlib
import random
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "check"))
import city_alley_kit as kit  # noqa: E402
from cc0_assets import (  # noqa: E402
    LOCAL_CONTENT,
    PolyHaven,
    PolyHavenModel,
    PolyHavenSky,
    cook,
    download_all,
    look_rotation,
    write_maps,
    write_readme,
)
from downloads_directory import downloads_directory  # noqa: E402
from format_json import write_canonical  # noqa: E402
from material_library import PINS, Scan  # noqa: E402
from mesh_parts import mesh_parts  # noqa: E402

DOWNLOADS = downloads_directory() / "city_alley"
MODELS_DIRECTORY = LOCAL_CONTENT / "models"
SCENES_DIRECTORY = LOCAL_CONTENT / "scenes" / "city_alley"
TEXTURES_DIRECTORY = LOCAL_CONTENT / "textures" / "city_alley"
TEXTURES_KEY = "engine://textures/city_alley"
ROAD_WETNESS = {False: "road_puddles", True: "road_after_rain"}  # by whether it is night

APARTMENTS = "modular_urban_apartments_facade"
FACTORY = "modular_factory_facade"
# The "dirt" of LayeredSurface.slang on the walls: marks them, and hides that the scans repeat every three meters.
WALL_DIRT = {(APARTMENTS, "plaster"): 0.12, (FACTORY, "brick"): 0.25}
# Walls whose scan gets a relief: the meters its texture spans, and the radius under which the normal map keeps detail.
WALL_RELIEF = {(FACTORY, "brick"): (3.0, 0.005)}

MODELS = {
    asset: PolyHavenModel(asset, files)
    for asset, files in json.loads(
        pathlib.Path(__file__).with_name("city_alley_models.json").read_text(encoding="utf-8")
    ).items()
}
# fmt: off
GROUND_MATERIALS = {
    "asphalt": PolyHaven("asphalt_02", (
        "28f5ba8690553f192c0e5e1a5ff40f34765b4b93f4cc7059b1a3e9c795b6c28c",
        "ffe49db71a0fd34c1e259625df66a302a237597d6ef655307987ec4e45bc6f21",
        "ed70e88640e4ed51cf1c3e57cb20db26983599b20b867c2526439e3a2c849fea")),
    "pavement": PolyHaven("concrete_pavement", (
        "e5a1cecfe7765cc0b24a6ab0abf492bd21c9e7af64e97fc46ef6021d0645fbd3",
        "72def937e418ccc9d7736c9b1f51ae22a127fa2a53a54f4d1fe4d3cf828b781c",
        "1ee3ab8013a6204c739b40ef9b87ccfdff32711525bccf94ee9b3c171aa731f6")),
    "concrete": PolyHaven("concrete_wall_006", (
        "daee26f5b5dae37e3fb2947c64f4045fd4e6d3b89884eb0d878ba6414746e8e8",
        "22bd9c17a6dfe3441f671cba1b40e2329767c79b6472004d1633aeac368d5210",
        "f1a60edecc22e1f6d0937ce4b65203e54a4b5d9abc720e5587d834a474ec6fe8")),
}
# fmt: on
OUTDOOR_SKY = PolyHavenSky("rural_asphalt_road", "325e8626aefa9cfdf66026bdfd669209d44cba1a32536e172db215e0e21a22d7")
ASPHALT_SCAN = Scan("asphalt_02")  # The same files with the height map, which GROUND_MATERIALS has no place for.

# glTF cannot say what these materials need: Poly Haven ships cut-out masks as separate files, and its previews show
# glass opaque and lamps unlit. "cutout" is (base color, mask), "glass" an opacity, "glow" a lamp's nits. The
# lamps are far dimmer than real bulbs (about 15000 and 64000 nits): their light entity already lights the scene, and
# rays that hit a real bulb would add the same light again.
MATERIAL_EDITS = {
    "exterior_aircon_unit": {
        "exterior_aircon_unit_02": {"cutout": ("02_diff_2k.jpg", "01_opacity_2k.png")},
        "exterior_aircon_unit_rusted_02": {"cutout": ("rusted_02_diff_2k.jpg", "rusted_02_opacity_2k.png")},
    },
    "plastic_crate_02": {"plastic_crate_02": {"cutout": ("diff_2k.jpg", "alpha_2k.png")}},
    "potted_plant_02": {"potted_plant_02_leaves": {"cutout": ("leaves_diff_2k.jpg", "leaves_alpha_2k.png")}},
    "weed_plant_02": {"weed_plant_02": {"cutout": ("diff_2k.jpg", "alpha_2k.png")}},
    "nettle_plant": {"nettle_plant": {"cutout": ("diff_2k.jpg", "alpha_2k.png")}},
    "modular_urban_apartments_facade": {"modular_urban_apartments_facade_glass": {"glass": 0.35}},
    FACTORY: {"modular_factory_facade_windows_glass": {"glass": 0.35}},
    "security_camera_01": {"security_camera_01_glass": {"glass": 0.3}},
    "industrial_wall_lamp": {
        "industrial_wall_lamp": {"glow": 127.0},
        "industrial_wall_lamp_glass": {"glass": 0.25},
    },
    "security_light": {"security_light_bulb": {"glow": 203.0}, "security_light_glass": {"glass": 0.3}},
}


def gltf_path(asset):
    return DOWNLOADS / asset / f"{asset}_2k.gltf"


def write_model(asset, directory):
    """Copy the downloaded glTF beside its README, with MATERIAL_EDITS applied."""
    from PIL import Image  # noqa: PLC0415  (only this step needs Pillow)

    for name, _, _ in MODELS[asset].downloads():
        target = directory / pathlib.PurePosixPath(name).relative_to(asset)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes((DOWNLOADS / name).read_bytes())
    gltf = json.loads(gltf_path(asset).read_text(encoding="utf-8"))
    for material in gltf["materials"]:
        edit = MATERIAL_EDITS.get(asset, {}).get(material["name"], {})
        surface = material["pbrMetallicRoughness"]
        if "cutout" in edit:
            color, mask = (directory / "textures" / f"{asset}_{suffix}" for suffix in edit["cutout"])
            image = Image.open(color).convert("RGB")
            image.putalpha(Image.open(mask).convert("L").resize(image.size))
            uri = f"textures/{material['name']}_cutout.png"
            image.save(directory / uri)
            gltf["images"].append({"uri": uri})
            gltf["textures"].append({"source": len(gltf["images"]) - 1})
            surface["baseColorTexture"] = {"index": len(gltf["textures"]) - 1}
            material.update({"alphaMode": "MASK", "alphaCutoff": 0.4, "doubleSided": True})
        if "glass" in edit:
            surface["baseColorFactor"] = [*surface.get("baseColorFactor", [1.0, 1.0, 1.0])[:3], edit["glass"]]
            material["alphaMode"] = "BLEND"
        if "glow" in edit:
            material.setdefault("emissiveFactor", [1.0, 0.8, 0.55])
            material["extensions"] = {"KHR_materials_emissive_strength": {"emissiveStrength": edit["glow"]}}
            gltf["extensionsUsed"] = sorted({*gltf.get("extensionsUsed", []), *material["extensions"]})
    path = directory / f"{asset}.gltf"
    path.write_text(json.dumps(gltf, indent=1) + "\n", encoding="utf-8", newline="\n")
    return path


def rotation_matrix(pitch, yaw, roll):
    """Columns are the turned axes; the engine applies yaw, then pitch, then roll."""
    p, y, r = (math.radians(angle) for angle in (pitch, yaw, roll))
    turn_y = ((math.cos(y), 0, math.sin(y)), (0, 1, 0), (-math.sin(y), 0, math.cos(y)))
    turn_x = ((1, 0, 0), (0, math.cos(p), -math.sin(p)), (0, math.sin(p), math.cos(p)))
    turn_z = ((math.cos(r), -math.sin(r), 0), (math.sin(r), math.cos(r), 0), (0, 0, 1))
    return multiply(multiply(turn_y, turn_x), turn_z)


def multiply(a, b):
    return tuple(tuple(sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)) for i in range(3))


def transform(matrix, point):
    return [sum(matrix[i][k] * point[k] for k in range(3)) for i in range(3)]


def euler_degrees(matrix):
    pitch = math.asin(max(-1.0, min(1.0, -matrix[1][2])))
    if abs(matrix[1][2]) > 0.9999:
        return [math.degrees(pitch), math.degrees(math.atan2(-matrix[2][0], matrix[0][0])), 0.0]
    yaw = math.atan2(matrix[0][2], matrix[2][2])
    roll = math.atan2(matrix[1][0], matrix[1][1])
    return [math.degrees(angle) for angle in (pitch, yaw, roll)]


def model_parts(asset):
    """{node name: (mesh key, position, rotation matrix, scale)} in the engine's axes: the cooker turns glTF models by
    180 degrees about +Y."""
    if asset == "city_alley_kit":
        identity = rotation_matrix(0, 0, 0)
        return {
            name: (f"engine://models/{asset}/mesh_{name}", [0.0, 0.0, 0.0], identity, 1.0) for name in kit.PART_NAMES
        }
    parts = {}
    meshes = mesh_parts(gltf_path(asset))
    for node in json.loads(gltf_path(asset).read_text(encoding="utf-8"))["nodes"]:
        if "mesh" not in node:
            continue
        x, y, z = node.get("translation", (0.0, 0.0, 0.0))
        qx, qy, qz, qw = node.get("rotation", (0.0, 0.0, 0.0, 1.0))
        qx, qz = -qx, -qz
        matrix = (
            (1 - 2 * (qy * qy + qz * qz), 2 * (qx * qy - qz * qw), 2 * (qx * qz + qy * qw)),
            (2 * (qx * qy + qz * qw), 1 - 2 * (qx * qx + qz * qz), 2 * (qy * qz - qx * qw)),
            (2 * (qx * qz - qy * qw), 2 * (qy * qz + qx * qw), 1 - 2 * (qx * qx + qy * qy)),
        )
        key = f"engine://models/{asset}/{meshes[node['mesh']]}"
        parts[node["name"]] = (key, [-x, y, -z], matrix, node.get("scale", (1.0,))[0])
    return parts


class Level:
    def __init__(self, night):
        self.night = night
        self.entities = []
        self.parts = {asset: model_parts(asset) for asset in [*MODELS, "city_alley_kit"]}
        self.counts = {}

    def add(self, name, components):
        self.counts[name] = self.counts.get(name, 0) + 1
        if self.counts[name] > 1:
            name = f"{name}_{self.counts[name]}"
        self.entities.append({"name": name, "components": components})

    def place(self, asset, position, yaw=0.0, *, parts=None, pivot=None, pitch=0.0, roll=0.0, scale=1.0,
              cast_shadows=True):  # fmt: skip
        """Put a model, or only some of its named parts, on `position`. A kit file spreads its parts out like a
        catalog, so `pivot` names the part whose own origin is the one placed there (a single part is its own pivot)."""
        turn = rotation_matrix(pitch, yaw, roll)
        if parts and len(parts) == 1:
            pivot = parts[0]
        origin = self.parts[asset][pivot][1] if pivot else (0.0, 0.0, 0.0)
        for name in parts or self.parts[asset]:
            key, offset, matrix, part_scale = self.parts[asset][name]
            moved = transform(turn, [(offset[i] - origin[i]) * scale for i in range(3)])
            components = {
                "Mesh": {"mesh_asset_path": key},
                "Transform": {
                    "position": [round(position[i] + moved[i], 4) for i in range(3)],
                    "rotation": [round(angle, 3) + 0.0 for angle in euler_degrees(multiply(turn, matrix))],
                },
            }
            if not cast_shadows:
                components["Mesh"]["cast_shadows"] = False
            if scale * part_scale != 1.0:
                components["Transform"]["scale"] = [round(scale * part_scale, 4)] * 3
            self.add(name, components)

    def kit(self, part, position=(0.0, 0.0, 0.0), yaw=0.0, **options):
        self.place("city_alley_kit", position, yaw, parts=[part], **options)

    def box(self, name, low, high, tint):
        self.add(
            name,
            {
                "MaterialOverride": {"tint_color": [*tint, 1.0]},
                "Mesh": {"mesh_asset_path": "engine://primitives/box"},
                "Transform": {
                    "position": [round((a + b) / 2, 4) for a, b in zip(low, high, strict=True)],
                    "scale": [round(b - a, 4) for a, b in zip(low, high, strict=True)],
                },
            },
        )


BAY_M = 3.0
FLOOR_M = 3.0
ROOM_FRONT_M = 0.4  # From the street side of a wall to the room behind its window.
ROOMS_END_M = ROOM_FRONT_M + kit.ROOM_DEPTH_M + 0.05  # From the facade to the building's body behind the rooms.


# x and z on the wall, and the yaw of the wall: two over the alley, then those across the streets at its ends.
STREET_LAMPS = (
    (-kit.HALF_ALLEY_M + 0.02, -4.4, -90.0),
    (kit.HALF_ALLEY_M - 0.02, 8.6, 90.0),
    (-2.2, -22.98, 180.0),
    (2.35, 21.98, 0.0),
    (-16.5, -22.98, 180.0),
    (16.5, 21.98, 0.0),
)


def facing(yaw):
    return transform(rotation_matrix(0.0, yaw, 0.0), (0.0, 0.0, -1.0))


HOUSE_DEPTH_M = 3 * BAY_M


def bay_width(piece):
    return 2 * BAY_M if "garage" in piece else BAY_M


def facade(level, asset, floors, position, yaw, generator, crown_height):
    """Stack rows of wall pieces. `floors[0]` is the ground floor; every row lists its pieces from the building's left
    to its right as seen from the street, and the first piece starts at `position`."""
    turn = rotation_matrix(0, yaw, 0)
    parts = level.parts[asset]

    def put(name, along, height, forward=0.0):
        # A piece reaches from its origin toward the engine's +X, which is the viewer's left.
        offset = transform(turn, (-along, height, -forward))
        level.place(asset, [position[i] + offset[i] for i in range(3)], yaw, parts=[name])

    for floor, row in enumerate(floors):
        along = 0.0
        for piece in row:
            width = bay_width(piece)
            end = along + width
            put(f"wall_{piece}", end, floor * FLOOR_M)
            if piece in parts:
                put(piece, end, floor * FLOOR_M)
            if floor == 0:
                strip = f"dado_{piece}" if f"dado_{piece}" in parts else "dado_standard_standard_01"
                put(strip, end, 0.0)
            if "window" in piece:
                lit = level.night and generator.random() < 0.42
                room = generator.choice(("room_warm", "room_warm", "room_cool")) if lit else "room_dark"
                curtains = "half" if round(along / BAY_M + 2 * floor) % 3 == 0 else "open"
                center = transform(turn, (-(end - width / 2), floor * FLOOR_M + 0.2, ROOM_FRONT_M))
                # The facade and the building's body already keep the sun out.
                level.kit(f"{room}_{curtains}", [position[i] + center[i] for i in range(3)], yaw, cast_shadows=False)
            for bay in range(round(width / BAY_M)):
                bay_end = along + (bay + 1) * BAY_M
                if floor + 1 < len(floors):
                    cornice = "cornice_standard_standard_01"
                    put(
                        cornice if cornice in parts else "cornice01_standard_standard_01",
                        bay_end,
                        (floor + 1) * FLOOR_M - 0.1,
                    )
                else:
                    put("crown_standard_standard_01", bay_end, (floor + 1) * FLOOR_M - crown_height)
            along = end


APARTMENT_WINDOWS = (
    "window_centered_small",
    "window_centered_double",
    "window_centered_large",
    "window_centered_small",
)
FACTORY_WINDOWS = ("window_centered_large", "window_centered_medium", "window_centered_double", "window_centered_large")


STREET_GROUND_FLOORS = {
    APARTMENTS: ("window_centered_large_02", "door_centered_small_01", "window_centered_double_02",
                 "door_centered_large_01", "window_centered_large_02", "window_centered_double_02"),
    FACTORY: ("window_centered_double_02", "door_garage_centered_01", "door_recessed_small_01",
              "window_centered_large_02", "window_centered_double_02"),
}  # fmt: skip


def street_house(level, asset, bays, floors, position, yaw, generator):
    """A house along the streets at the alley's ends: a facade as facade() places it, and the body behind its rooms."""
    ground = []
    for piece in STREET_GROUND_FLOORS[asset]:
        if sum(map(bay_width, ground)) < bays * BAY_M:
            ground.append(piece)
    windows, variants = (APARTMENT_WINDOWS, 3) if asset == APARTMENTS else (FACTORY_WINDOWS, 2)
    first = generator.randrange(4)
    upper = [
        [f"{windows[(bay + floor + first) % 4]}_{(floor - 1) % variants + 1:02}" for bay in range(bays)]
        for floor in range(1, floors)
    ]
    facade(level, asset, [ground, *upper], position, yaw, generator, 0.0)
    turn = rotation_matrix(0, yaw, 0)
    width, top = bays * BAY_M, floors * FLOOR_M + 0.1 - position[1]
    for name, low, high in (
        ("Body", (-width, -position[1], ROOMS_END_M), (0.0, top, 6.0)),
        ("Eaves", (0.01 - width, top - 0.05, 0.02), (-0.01, top, ROOMS_END_M)),
        ("Gable", (-width, -position[1], 0.02), (0.01 - width, top, ROOMS_END_M)),
        ("Gable", (-0.01, -position[1], 0.02), (0.0, top, ROOMS_END_M)),
    ):
        corners = zip(transform(turn, low), transform(turn, high), position, strict=True)
        sides = [sorted((a + at, b + at)) for a, b, at in corners]
        level.box(f"Street{name}", [side[0] for side in sides], [side[1] for side in sides], (0.3, 0.28, 0.26))


def build_cross_streets(level, generator):
    """The streets go on past the alley's own houses, and a house across each of their ends closes the view."""
    curb = kit.KERB_HEIGHT_M
    end = kit.STREET_END_M
    for alley_z, wall_z, yaw, opposite, floors in (
        (kit.ALLEY_FAR_Z, -23.0, 180.0, FACTORY, 4),
        (kit.ALLEY_NEAR_Z, 22.0, 0.0, APARTMENTS, 3),
    ):
        back = 1 if yaw else -1  # Toward the alley.
        for side in (-1, 1):
            # A facade begins at its left end as seen from the street.
            start = 9.0 if side * back > 0 else 9.0 + 4 * BAY_M
            street_house(level, opposite, 4, floors, (side * start, curb, wall_z), yaw, generator)
            beside, beside_floors = (FACTORY, 4) if side < 0 else (APARTMENTS, 3)
            start = end if side * back > 0 else end - 3 * BAY_M
            street_house(level, beside, 3, beside_floors, (side * start, 0.0, alley_z), 180.0 - yaw, generator)
            low_z, high_z = sorted((alley_z, wall_z))
            across = low_z if side > 0 else high_z
            street_house(level, APARTMENTS, 3, 4, (side * end, curb, across), side * 90.0, generator)


def build_street(level):
    generator = random.Random(11)
    for part in ("road", "cross_streets", "sidewalks", "cables"):
        level.kit(part)

    half = kit.HALF_ALLEY_M
    near, far = kit.ALLEY_NEAR_Z, kit.ALLEY_FAR_Z
    curb = kit.KERB_HEIGHT_M
    # Left of the alley: plastered apartments that face +X. Seen from the alley their left end is the near end.
    ground = [
        "window_centered_large_02",
        "door_centered_small_01",
        "window_centered_double_02",
        "standard_standard_01",
        "door_centered_large_01",
        "window_centered_large_02",
        "standard_standard_01",
        "door_centered_small_02",
        "window_centered_double_02",
    ]
    upper = [[f"{APARTMENT_WINDOWS[(bay * 3 + 1) % 4]}_{floor:02}" for bay in range(9)] for floor in (1, 2, 3)]
    facade(level, "modular_urban_apartments_facade", [ground, *upper], (-half, curb, near), -90.0, generator, 0.0)
    # Right: a brick workshop that faces -X; its left end is the far end.
    ground = [
        "window_centered_large_02",
        "door_centered_small_01",
        "door_garage_centered_01",
        "door_recessed_small_01",
        "window_centered_double_02",
        "door_garage_door_01",
        "window_centered_large_02",
    ]
    upper = [[f"{FACTORY_WINDOWS[(bay * 3 + floor) % 4]}_{floor:02}" for bay in range(9)] for floor in (1, 2)]
    facade(level, FACTORY, [ground, *upper], (half, curb, far), 90.0, generator, 0.0)
    # Both ends look across a street at another house.
    ends = [["window_centered_large_02", "door_centered_large_01", "window_centered_double_02",
             "door_centered_small_01", "window_centered_large_02", "standard_standard_01"]]  # fmt: skip
    ends += [[f"{APARTMENT_WINDOWS[(bay + floor) % 4]}_{floor:02}" for bay in range(6)] for floor in (1, 2, 3)]
    facade(level, "modular_urban_apartments_facade", ends, (-9.0, curb, -23.0), 180.0, generator, 0.0)
    ends = [["window_centered_large_02", "door_garage_centered_01", "door_recessed_small_01",
             "window_centered_double_02", "window_centered_large_02"]]  # fmt: skip
    ends += [[f"{FACTORY_WINDOWS[(bay + floor) % 4]}_{floor:02}" for bay in range(6)] for floor in (1, 2)]
    facade(level, FACTORY, ends, (9.0, curb, 22.0), 0.0, generator, 0.0)
    # The ends of the alley's houses on those streets have no windows: their rooms would lie across the alley's rooms.
    for side, asset, floors in ((-1, "modular_urban_apartments_facade", 4), (1, FACTORY, 3)):
        for z, yaw in ((far, 0.0), (near, 180.0)):
            plain = "standard_standard_01"
            rows = [[plain, "door_centered_small_01", plain]] + [[plain] * 3] * (floors - 1)
            left = half if side > 0 else -half - HOUSE_DEPTH_M
            start = left if yaw else left + HOUSE_DEPTH_M
            facade(level, asset, rows, (start, 0.0, z), yaw, generator, 0.0)
    # The buildings' bodies behind the facades' rooms: they block light and carry the roofs.
    wall = (0.3, 0.28, 0.26)
    outer = half + HOUSE_DEPTH_M
    level.box("BodyLeft", [-outer, 0.0, far + 0.3], [-half - ROOMS_END_M, 12.1, near - 0.3], wall)
    level.box("BodyRight", [half + ROOMS_END_M, 0.0, far + 0.3], [outer, 9.1, near - 0.3], wall)
    level.box("BodyFar", [-9.0, 0.0, -29.0], [9.0, 12.1, -23.0 - ROOMS_END_M], wall)
    level.box("BodyNear", [-9.0, 0.0, 22.0 + ROOMS_END_M], [9.0, 9.1, 28.0], wall)
    # Gable ends, which also close the rooms off from the sky. The rooms' side walls lie 2 cm inside the alley's ends: a
    # gable in the same plane would show in front of them or not, depending on what is drawn first.
    for side, top in ((-1, 12.1), (1, 9.1)):
        for z0, z1 in ((far + 0.005, far + 0.015), (near - 0.015, near - 0.005)):
            x0, x1 = sorted((side * (half + 0.02), side * (half + ROOMS_END_M)))
            level.box("Gable", [x0, 0.0, z0], [x1, top, z1], wall)
        x0, x1 = sorted((side * (half + 0.02), side * (half + ROOMS_END_M)))
        level.box("Eaves", [x0, top - 0.05, far], [x1, top, near], wall)
    for z0, z1, top in ((-23.0 - ROOMS_END_M, -23.02, 12.1), (22.02, 22.0 + ROOMS_END_M, 9.1)):
        level.box("Eaves", [-9.0, top - 0.05, z0], [9.0, top, z1], wall)
    build_cross_streets(level, generator)


def fire_escape(level, z):
    """Two balconies with a stair between them and a ladder below, on the left wall."""
    asset = "modular_fire_escape"
    wall = -kit.HALF_ALLEY_M
    base = kit.KERB_HEIGHT_M + FLOOR_M
    # Heights are the platforms' node origins; their walking surface is 7 cm above.
    lower = base + 0.0
    upper = lower + 3.0
    back = -0.85
    for part, height, dx, dz in (
        ("modular_fire_escape_platform_bottom", lower, 0.0, 0.0),
        ("modular_fire_escape_railing_bottom", lower + 0.7, 0.1, 0.21),
        ("modular_fire_escape_stairs", lower + 2.45, 0.13, 0.3),
        ("modular_fire_escape_platform_middle", upper, 0.04, 0.0),
        ("modular_fire_escape_railing_middle", upper + 0.7, 0.11, 0.25),
        ("modular_fire_escape_ladder_bottom", lower + 0.55, 1.9, 0.52),
    ):
        # glTF offsets (dx to the right, dz away from the wall) become +Z-ward and +X-ward on the wall facing +X.
        position = [wall - back + dz, height, z - dx]
        level.place(asset, position, -90.0, parts=[part])


def build_props(level):
    curb = kit.KERB_HEIGHT_M
    left, right = -kit.HALF_ALLEY_M, kit.HALF_ALLEY_M
    left_yaw, right_yaw = -90.0, 90.0  # Facing away from the wall.

    fire_escape(level, 1.6)

    # Wall fittings. The air conditioner's pivot is 0.22 m in front of its back.
    air_conditioner = "exterior_aircon_unit"
    level.place(
        air_conditioner,
        [left + 0.23, 2.25, 5.3],
        left_yaw,
        parts=[air_conditioner],
    )
    rusted = "exterior_aircon_unit_rusted"
    for x, y, z, yaw in (
        (right - 0.23, 3.75, 1.2, right_yaw),
        (right - 0.23, 3.75, 0.2, right_yaw),
        (left + 0.23, 3.7, -6.4, left_yaw),
    ):
        level.place(air_conditioner, [x, y, z], yaw, parts=[rusted])
    pipe = "modular_metal_gutter_section"
    for x, z, top in ((left + 0.12, 4.0, 12), (left + 0.12, -8.0, 12), (right - 0.12, 4.0, 9), (right - 0.12, -5.0, 9)):
        for meter in range(top):
            level.place("modular_metal_gutter", [x, curb + 0.05 + meter, z], parts=[pipe])
            if meter % 3 == 1:
                level.place("modular_metal_gutter", [x, curb + meter, z], parts=["modular_metal_gutter_coupler"])
    for x, y, z, yaw in (
        (right - 0.01, 2.75, 2.5, right_yaw),
        (left + 0.01, 2.65, -1.0, left_yaw),
        (right - 0.01, 2.75, -9.5, right_yaw),
        (left + 0.01, 2.65, 4.45, left_yaw),
    ):
        level.place("industrial_wall_lamp", [x, y, z], yaw)
    level.place("security_camera_01", [right - 0.31, 3.0, 5.6], right_yaw + 25.0)
    for x, z, yaw in STREET_LAMPS:
        level.kit("lamp_arm", [x, 4.7, z], yaw)
        out_x, _, out_z = facing(yaw)
        level.place("security_light", [x + out_x * 1.1, 4.82, z + out_z * 1.1], yaw)
    level.kit("awning", [left + 0.02, 2.95, 8.5], left_yaw)
    level.kit("sign_board_lit" if level.night else "sign_board", [right - 0.02, 2.5, -2.6], right_yaw)
    level.place("rollershutter_door", [left + 0.02, curb, -6.5], left_yaw, parts=["rollershutter_door_graffiti"])

    # Left kerb, near to far.
    level.place("planter_box_02", [left + 0.42, curb, 6.7], left_yaw)
    level.place("potted_plant_02", [left + 0.45, curb, 10.1], 40.0)
    level.place("plastic_monobloc_chair_01", [left + 0.5, curb, 7.7], left_yaw + 14.0)
    level.place("utility_box_02", [left + 0.3, curb, 2.95], left_yaw)
    rust = [name for name in level.parts["metal_trash_can"] if "rust" in name]
    clean = [name for name in level.parts["metal_trash_can"] if "rust" not in name]
    level.place("metal_trash_can", [left + 0.45, curb, 1.6], 70.0, parts=clean, pivot="metal_trash_can")
    level.place("metal_trash_can", [left + 0.42, curb, -2.9], -35.0, parts=rust, pivot="metal_trash_can_rust")
    for x, y, z, yaw in (
        (left + 0.5, curb, 0.75, 20.0),
        (left + 0.95, 0.0, 0.35, 140.0),
        (left + 0.42, curb, 0.1, 250.0),
        (left + 0.5, curb, -3.65, 80.0),
    ):
        level.place("trashbag", [x, y - 0.01, z], yaw)
    level.place("concrete_road_barrier_02", [left + 0.42, curb, -10.0], left_yaw + 4.0)
    level.place("old_tyre", [left + 0.75, curb + 0.08, -8.9], 25.0, pitch=90.0)

    # Right kerb, near to far.
    level.place("wooden_crate_02", [right - 0.42, curb, 5.4], 3.0)
    level.place("cardboard_box_01", [right - 0.4, curb + 0.45, 5.6], 24.0)
    level.place("cardboard_box_01", [right - 0.45, curb, 4.55], -12.0)
    for x, y, z, yaw in (
        (right - 0.4, 0.0, -1.0, 4.0),
        (right - 0.42, 0.25, -1.02, -7.0),
        (right - 0.38, 0.5, -0.98, 11.0),
        (right - 0.45, 0.0, -1.62, 32.0),
    ):
        level.place("plastic_crate_02", [x, curb + y, z], yaw + 90.0)
    level.place("barrel_03", [right - 0.45, curb, -4.3], 30.0)
    level.place("barrel_03", [right - 0.5, curb, -5.45], 110.0)
    old = [name for name in level.parts["fire_hydrant"] if "aged" in name]
    level.place(
        "fire_hydrant",
        [right - 0.5, curb, 9.9],
        right_yaw,
        parts=old,
        pivot="fire_hydrant_aged",
    )
    level.place("potted_plant_02", [right - 0.42, curb, 1.75], 200.0, scale=0.9)

    # Street.
    level.kit("leaves")
    manhole_x, manhole_z = kit.MANHOLE
    # The model reaches 0.039 m up: its rim ends a few millimeters above the road.
    level.place("water_manhole_cover", [manhole_x, kit.road_height(*kit.MANHOLE) - 0.034, manhole_z], 15.0)
    level.place("covered_car", [3.6, 0.0, -18.2], 90.0)
    level.place("covered_car", [-4.4, 0.0, 17.4], 90.0)

    # Weeds in the joint between the wall and the pavement, and between kerb and road.
    generator = random.Random(23)
    for index in range(46):
        side = generator.choice((-1, 1))
        z = generator.uniform(-12.0, 11.5)
        at_wall = generator.random() < 0.55
        x = side * (kit.HALF_ALLEY_M - 0.07 if at_wall else kit.HALF_ROAD_M - 0.02)
        y = curb if at_wall else kit.road_height(x, z) - 0.01
        asset = "weed_plant_02" if index % 3 else "nettle_plant"
        part = generator.choice([name for name in level.parts[asset] if "small" not in name])
        level.place(
            asset,
            [x, y, z],
            generator.uniform(0, 360),
            parts=[part],
            scale=round(generator.uniform(1.1, 2.0), 2),
            cast_shadows=False,
        )


def build_decals(level):
    def cover_road(name, image, **fields):
        level.add(
            name,
            {
                "Decal": {
                    "base_color_texture_path": f"{TEXTURES_KEY}/{image}",
                    "size_m": [2 * kit.HALF_ROAD_M, kit.ALLEY_NEAR_Z - kit.ALLEY_FAR_Z, 0.12],
                    **fields,
                },
                "Transform": {
                    "position": [0.0, 0.0, (kit.ALLEY_NEAR_Z + kit.ALLEY_FAR_Z) / 2],
                    "rotation": [-90.0, 0.0, 0.0],
                },
            },
        )

    cover_road("RoadMarks", "road_marks", roughness=0.55, roughness_blend=0.7)
    cover_road("RoadSand", "road_sand", roughness=0.95, roughness_blend=1.0, sort_order=1)
    cover_road("RoadWetness", ROAD_WETNESS[level.night], opacity=0.0, wetness_ratio=1.0)
    import city_alley_stains  # noqa: PLC0415  (only building the level needs numpy)

    # Mud would hardly show on brick, which is as dark; what marks old brick is soot.
    for houses, side, color in (
        (APARTMENTS, -1, city_alley_stains.MUD),
        (FACTORY, 1, city_alley_stains.SOOT),
    ):
        city_alley_stains.place_stains(level, houses, side, color, gltf_path, TEXTURES_KEY)


def light(level, name, kind, position, components, target=None):
    transform_component = {"position": position}
    if target:
        transform_component["rotation"] = look_rotation(position, target)
    level.add(name, {kind: components, "Transform": transform_component})


def build_lighting(level):
    if not level.night:
        level.add(
            "SunAndSky",
            {
                # The material samples' sky and sun, turned 29.5 degrees so that the sun looks into the alley.
                "DirectionalLight": {
                    "color": [1.0, 0.96, 0.9],
                    "contact_shadow_length_m": 0.15,
                    "illuminance_lux": 94000.0,
                    "shadow_max_distance_m": 45.0,
                    "shadow_normal_bias_m": 0.012,
                },
                "Environment": {
                    "sky_luminance_nits": 15000.0,
                    "sky_texture_path": f"engine://skies/{OUTDOOR_SKY.asset}",
                    "sky_yaw_deg": 50.0,
                },
                "Fog": {},
                "Transform": {"rotation": [-45.44, -166.02, 0.0]},
            },
        )
    else:
        level.add(
            "MoonAndSky",
            {
                "DirectionalLight": {
                    "color": [0.62, 0.72, 1.0],
                    "contact_shadow_length_m": 0.15,
                    "illuminance_lux": 1.5,
                    "shadow_max_distance_m": 45.0,
                    "shadow_normal_bias_m": 0.012,
                },
                "Environment": {
                    "ground_color": [0.05, 0.05, 0.06],
                    "sky_horizon_color": [0.12, 0.11, 0.16],
                    "sky_luminance_nits": 2.0,
                    "sky_zenith_color": [0.02, 0.04, 0.12],
                },
                "Fog": {
                    "Fog.ambient_radiance_nits": [0.253, 0.304, 0.456],
                    "Fog.anisotropy": 0.5,
                    "Fog.density_per_m": 0.006,
                    "Fog.enabled": True,
                    "Fog.height_density_per_m": 0.02,
                    "Fog.height_falloff_per_m": 0.6,
                    "Fog.max_distance_m": 45.0,
                },
                "Transform": {"rotation": [-52.0, 28.0, 0.0]},
            },
        )
        left, right = -kit.HALF_ALLEY_M, kit.HALF_ALLEY_M
        for index, (x, z, yaw) in enumerate(STREET_LAMPS):
            out_x, _, out_z = facing(yaw)
            x, z = x + out_x * 1.1, z + out_z * 1.1
            in_alley = abs(out_x) > 0.5
            lamp = {
                "cast_shadows": in_alley,
                "color": [1.0, 0.84, 0.62],
                "inner_cone_deg": 38.0,
                "intensity_lm": 5200.0,
                "outer_cone_deg": 68.0,
                "range_m": 16.0,
                "source_mesh": "security_light" if index == 0 else f"security_light_{index + 1}",
                "toon_key_light": in_alley,
            }
            target = [x * 0.55, 0.0, z] if in_alley else [x, 0.0, z + out_z]
            light(level, "StreetLamp", "SpotLight", [x, 4.55, z], lamp, target)
        for source, x, y, z in (
            ("industrial_wall_lamp", right - 0.28, 2.75, 2.5),
            ("industrial_wall_lamp_2", left + 0.28, 2.65, -1.0),
            ("industrial_wall_lamp_3", right - 0.28, 2.75, -9.5),
            ("industrial_wall_lamp_4", left + 0.28, 2.65, 4.45),
        ):
            lamp = {
                "cast_shadows": True,
                "color": [1.0, 0.7, 0.42],
                "intensity_lm": 700.0,
                "range_m": 7.0,
                "source_mesh": source,
            }
            light(level, "WallLamp", "PointLight", [x, y, z], lamp)
        # The lit faces of the sign: the lumens follow from their size and the luminance of the painted face.
        sign = {
            "cast_shadows": True,
            "intensity_lm": 91.6,
            "range_m": 14.0,
            "size_m": [0.54, 0.84],
            "source_mesh": "sign_board_lit",
            "two_sided": True,
        }
        light(level, "SignLight", "RectLight", [right - 0.44, 2.95, -2.6], sign)
        shop = {"cast_shadows": True, "color": [0.45, 0.85, 1.0], "intensity_lm": 420.0, "range_m": 6.0}
        light(level, "AwningLight", "PointLight", [left + 0.45, 2.25, 8.5], shop)

    # The volume holds the rooms too: a surface outside it gets the light of the open sky.
    level.add(
        "AlleyGi",
        {
            "GiVolume": {"half_extents_m": [round(kit.HALF_ALLEY_M + ROOMS_END_M, 4), 6.6, 22.5 + ROOMS_END_M]},
            "Transform": {"position": [0.0, 6.3, -0.5]},
        },
    )
    # The streets are seen from afar, so their probes stand further apart. Where volumes overlap, the smaller one wins.
    for alley_z, wall_z in ((kit.ALLEY_FAR_Z, -23.0), (kit.ALLEY_NEAR_Z, 22.0)):
        half_z = abs(wall_z - alley_z) / 2 + ROOMS_END_M
        level.add(
            "StreetGi",
            {
                "GiVolume": {
                    "half_extents_m": [kit.STREET_END_M + ROOMS_END_M, 6.6, half_z],
                    "probe_spacing_m": 3.0,
                },
                "Transform": {"position": [0.0, 6.3, (alley_z + wall_z) / 2]},
            },
        )
    # The boxes reach 0.2 m past the walls and the ground, further than the blend, so that both use only the probes.
    for z in (8.5, -0.5, -9.5):
        level.add(
            "AlleyProbe",
            {
                "ReflectionProbe": {"blend_distance_m": 0.15, "half_extents_m": [3.1, 3.2, 5.0]},
                "Transform": {"position": [0.0, 3.0, z]},
            },
        )


CHARACTER_POSITION = [0.35, 0.0, 0.0]
NIGHT_EV100 = 4.4
DAY_EV100 = {"Wall": 12.5}  # This wall is in shade; the other shots look at sunlit surfaces.
SHOTS = {  # position, target, vertical field of view
    "Wide": ([-0.9, 1.7, 11.4], [0.25, 2.0, -3.0], 52.0),
    "Behind": ([1.05, 1.62, 2.9], [0.0, 1.35, -4.0], 50.0),
    "Medium": ([-0.55, 1.35, -2.1], [0.3, 1.12, 0.0], 38.0),
    "Wall": ([-0.9, 1.75, 4.6], [-2.9, 1.5, 3.4], 45.0),
    "Ground": ([0.6, 0.3, 2.6], [-0.35, 0.72, -3.0], 52.0),
}


def build_shots(level):
    for index, (name, (position, target, fov_y_deg)) in enumerate(SHOTS.items()):
        components = {
            "Camera": {} if index == 0 else {"is_active": False},
            "Exposure": {"ev100": NIGHT_EV100 if level.night else DAY_EV100.get(name, 14.2)},
            "PostProcess": {"ao.enabled": True, "bloom.enabled": True, "bloom.intensity_scale": 0.05},
            "Projection": {"far_plane_m": 300.0, "fov_y_deg": fov_y_deg, "near_plane_m": 0.05},
            "Transform": {"position": position, "rotation": look_rotation(position, target)},
        }
        if index == 0:
            components["FreeFlyCamera"] = {}
        level.add(f"Shot_{name}", components)


def build_scene(night):
    level = Level(night)
    build_shots(level)
    build_lighting(level)
    build_street(level)
    build_props(level)
    build_decals(level)
    character = {
        "path": "engine://prefabs/lookdev_day/character.prefab.json",
    }
    level.add(
        "Character", {"prefab": character, "Transform": {"position": CHARACTER_POSITION, "rotation": [0.0, 12.0, 0.0]}}
    )
    return {
        "schema_version": 5,
        "scene_name": "city_alley_night" if night else "city_alley_day",
        "entities": level.entities,
    }


def cook_wall(asset, name, dirt):
    """Puts LayeredSurface.slang over the scan's textures, in place of the model's own material."""
    from height_from_normal import write_color_with_height  # noqa: PLC0415  (only building the level needs numpy)

    gltf = json.loads(gltf_path(asset).read_text(encoding="utf-8"))
    model_key = f"engine://models/{asset}"
    index = next(i for i, material in enumerate(gltf["materials"]) if material["name"] == f"{asset}_{name}")
    material = gltf["materials"][index]
    color_index = material["pbrMetallicRoughness"]["baseColorTexture"]["index"]
    normal_index = material["normalTexture"]["index"]
    albedo_key = f"{model_key}/tex_{color_index}_albedo"
    relief = {}
    if (asset, name) in WALL_RELIEF:
        color, normal = (
            gltf_path(asset).parent / gltf["images"][gltf["textures"][texture]["source"]]["uri"]
            for texture in (color_index, normal_index)
        )
        image = TEXTURES_DIRECTORY / f"{name}_color_height.png"
        relief["relief_depth_m"] = round(write_color_with_height(image, color, normal, *WALL_RELIEF[asset, name]), 4)
        albedo_key = f"{TEXTURES_KEY}/{image.stem}"
        cook(image, albedo_key, "--compress-textures")
    path = MODELS_DIRECTORY / asset / f"{name}.material.json"
    write_canonical(
        path,
        {
            "schema_version": 1,
            "albedo_texture": albedo_key,
            "base_color": [1.0, 1.0, 1.0, 1.0],
            "custom_params": [0.0, dirt, 0.0, 0.0],
            "custom_shader": "engine://shaders/LayeredSurface.slang",
            "custom_texture": f"{TEXTURES_KEY}/layer_noise",
            "double_sided": True,
            "metallic": 0.0,
            "normal_texture": f"{model_key}/tex_{normal_index}_normal",
            "orm_texture": f"{model_key}/orm_mat_{index}",
            "roughness": 1.0,
            **relief,
        },
    )
    cook(path, f"{model_key}/mat_{index}")


def cook_content():
    import city_alley_road  # noqa: PLC0415  (only building the level needs numpy)
    import city_alley_stains  # noqa: PLC0415
    from material_library_maps import write_layer_noise  # noqa: PLC0415

    for asset, model in MODELS.items():
        print(f"[fetch_city_alley] building {asset}")
        directory = MODELS_DIRECTORY / asset
        write_readme(asset, model, directory)
        cook(write_model(asset, directory), f"engine://models/{asset}", "--compress-textures")

    print("[fetch_city_alley] building city_alley_kit")
    directory = MODELS_DIRECTORY / "city_alley_kit"
    texture_sets = {}
    for name, source in GROUND_MATERIALS.items():
        write_readme(source.asset, source, directory / name)
        write_maps(source, DOWNLOADS, directory / name)
        texture_sets[name] = [f"{name}/{file}" for file in ("base_color.jpg", "normal.jpg", "orm.jpg")]
    cook(kit.write_kit(directory, texture_sets), "engine://models/city_alley_kit", "--compress-textures")
    asphalt_height = DOWNLOADS / PINS[ASPHALT_SCAN.asset]["height"][0]
    for name, path in city_alley_road.write_images(TEXTURES_DIRECTORY, asphalt_height).items():
        cook(path, f"{TEXTURES_KEY}/{name}", "--compress-textures")
    for name, path in city_alley_stains.write_images(TEXTURES_DIRECTORY).items():
        cook(path, f"{TEXTURES_KEY}/{name}")
    noise = TEXTURES_DIRECTORY / "layer_noise.png"
    write_layer_noise(noise)
    cook(noise, f"{TEXTURES_KEY}/layer_noise")
    for (asset, name), dirt in WALL_DIRT.items():
        cook_wall(asset, name, dirt)

    write_readme(OUTDOOR_SKY.asset, OUTDOOR_SKY, LOCAL_CONTENT / "skies" / OUTDOOR_SKY.asset)
    cook(DOWNLOADS / OUTDOOR_SKY.downloads()[0][0], f"engine://skies/{OUTDOOR_SKY.asset}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--scenes-only", action="store_true", help="write the scenes, keep the cooked models")
    args = parser.parse_args()

    download_all([*MODELS.values(), *GROUND_MATERIALS.values(), ASPHALT_SCAN, OUTDOOR_SKY], DOWNLOADS)
    if not args.scenes_only:
        cook_content()
    SCENES_DIRECTORY.mkdir(parents=True, exist_ok=True)
    for night in (False, True):
        path = SCENES_DIRECTORY / f"lookdev_{'night' if night else 'day'}.scene.json"
        write_canonical(path, build_scene(night))
        print(f"[fetch_city_alley] wrote {path}")


if __name__ == "__main__":
    main()
