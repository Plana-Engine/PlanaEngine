#!/usr/bin/env python3
"""Writes the horror sample's gray-box level: games/horror_sample/content/scenes/horror_sample.scene.json and the
prefabs it places (games/horror_sample/content/prefabs/). Standard library only; run it again after changing the layout
below, then scripts/format.sh to bring the JSON to its canonical form.

    python3 -B scripts/generate_horror_sample_level.py

The level is a closed hotel ground floor, 36 x 20 m (x -18..18, z -10..10), 3 m high under a ceiling: a ring corridor
2 m wide around a core of three rooms, with three rooms along the north wall, three along the south wall (the lobby in
the middle, where the player starts), the kitchen on the west side and the laundry on the east side; 11 rooms in all.
Every room has one door onto the corridor. The office (north-west) needs the office key, which lies in the bar (core
middle); the access card lies in the office and opens the kitchen; the kitchen's back door leads out to the loading
dock. Entity uuids are derived from entity names, so running the script again keeps them.
"""

import os
import sys
import uuid

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from format_json import write_canonical  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
GAME_CONTENT = os.path.join(ROOT, "games", "horror_sample", "content")
PREFAB_FOLDER = "horror_sample"
UUID_NAMESPACE = uuid.uuid5(uuid.NAMESPACE_URL, "plana://games/horror_sample")

WALL_HEIGHT_M = 3.0
WALL_THICKNESS_M = 0.2
DOOR_OPENING_WIDTH_M = 1.1
DOOR_WIDTH_M = 1.0
DOOR_HEIGHT_M = 2.1
DOOR_THICKNESS_M = 0.06
IDENTITY = [1.0, 0.0, 0.0, 0.0]
HALF_TURN_SINE = 0.70710677

# A door's rotation turns its local -Z (the side it swings toward) into the room it opens into; its panel runs along
# its local +X from the hinge. Keyed by the world direction the door swings toward.
DOOR_ROTATIONS = {
    "-z": IDENTITY,
    "+z": [0.0, 0.0, 1.0, 0.0],
    "-x": [HALF_TURN_SINE, 0.0, HALF_TURN_SINE, 0.0],
    "+x": [HALF_TURN_SINE, 0.0, -HALF_TURN_SINE, 0.0],
}
# Where the panel's local +X points in the world for each swing, to put the hinge at one edge of the opening.
DOOR_PANEL_DIRECTIONS = {"-z": (1.0, 0.0), "+z": (-1.0, 0.0), "-x": (0.0, -1.0), "+x": (0.0, 1.0)}

# Rooms: name, x range, z range. Doors: name, the wall line ("x" or "z" and its value), the center along the wall, the
# direction it swings toward (into its room) and its prefab (which lock it has).
ROOMS = [
    ("Office", (-18, -6), (-10, -6)),
    ("Lounge", (-6, 6), (-10, -6)),
    ("SecurityRoom", (6, 18), (-10, -6)),
    ("GuestRoom101", (-18, -6), (6, 10)),
    ("Lobby", (-6, 6), (6, 10)),
    ("GuestRoom102", (6, 18), (6, 10)),
    ("Kitchen", (-18, -14), (-6, 6)),
    ("Laundry", (14, 18), (-6, 6)),
    ("DiningRoom", (-12, -4), (-4, 4)),
    ("Bar", (-4, 4), (-4, 4)),
    ("LinenRoom", (4, 12), (-4, 4)),
]
DOORS = [
    ("OfficeDoor", ("z", -6.0), -9.0, "-z", "office_door"),
    ("LoungeDoor", ("z", -6.0), 0.0, "-z", "door"),
    ("SecurityRoomDoor", ("z", -6.0), 9.0, "-z", "door"),
    ("GuestRoom101Door", ("z", 6.0), -9.0, "+z", "door"),
    ("LobbyDoor", ("z", 6.0), 0.0, "+z", "door"),
    ("GuestRoom102Door", ("z", 6.0), 9.0, "+z", "door"),
    ("KitchenDoor", ("x", -14.0), 0.0, "-x", "kitchen_door"),
    ("LaundryDoor", ("x", 14.0), 0.0, "+x", "door"),
    ("DiningRoomDoor", ("z", 4.0), -8.0, "-z", "door"),
    ("BarDoor", ("z", -4.0), 0.0, "+z", "door"),
    ("LinenRoomDoor", ("z", 4.0), 8.0, "-z", "door"),
    ("LoadingDockDoor", ("x", -18.0), 3.0, "-x", "door"),
]
# Wall lines: axis and value of the line, and the range it runs along the other axis. Door openings are cut where a
# door stands on the same line.
WALLS = [
    # Outer walls; the loading dock is a walled yard west of the kitchen (x -22..-18, z 0..6), open to the sky.
    (("z", -10.0), (-18.0, 18.0)),
    (("z", 10.0), (-18.0, 18.0)),
    (("x", -18.0), (-10.0, 10.0)),
    (("x", 18.0), (-10.0, 10.0)),
    (("z", 0.0), (-22.0, -18.0)),
    (("z", 6.0), (-22.0, -18.0)),
    (("x", -22.0), (0.0, 6.0)),
    # The corridor's outer side and the walls between the outer rooms.
    (("z", -6.0), (-18.0, 18.0)),
    (("z", 6.0), (-18.0, 18.0)),
    (("x", -14.0), (-6.0, 6.0)),
    (("x", 14.0), (-6.0, 6.0)),
    (("x", -6.0), (-10.0, -6.0)),
    (("x", 6.0), (-10.0, -6.0)),
    (("x", -6.0), (6.0, 10.0)),
    (("x", 6.0), (6.0, 10.0)),
    # The core: its outer walls and the walls between its three rooms.
    (("z", -4.0), (-12.0, 12.0)),
    (("z", 4.0), (-12.0, 12.0)),
    (("x", -12.0), (-4.0, 4.0)),
    (("x", 12.0), (-4.0, 4.0)),
    (("x", -4.0), (-4.0, 4.0)),
    (("x", 4.0), (-4.0, 4.0)),
]
# Tables and what lies on them: name, position of the table's center on the floor, and the item prefabs with their
# offset along the table's width (x).
TABLES = [
    ("BarCounter", (0.0, -1.0), [("office_key", 0.0)]),
    ("OfficeDesk", (-14.0, -8.0), [("manager_memo", 0.2)]),
    ("LobbyDesk", (3.0, 8.5), [("front_desk_memo", 0.0)]),
    ("KitchenWorktop", (-16.8, -3.0), [("kitchen_memo", 0.0)]),
]
TABLE_SIZE_M = (1.4, 0.8, 0.7)
# The office desk's drawer, under its top on the east side (facing +X, its front 5 cm proud of the desk), holds the
# access card.
DRAWER_SIZE_M = (0.5, 0.12, 0.6)
OFFICE_DRAWER_FRONT_X = -13.25
# The memos: prefab, memo name and what it says.
MEMOS = [
    (
        "front_desk_memo",
        "front_desk_note",
        "프런트 인수인계: 사무실 열쇠는 바 카운터 위에 두었습니다. 사무실 책상 서랍도 잠그지 않았습니다.",
    ),
    (
        "manager_memo",
        "night_manager_note",
        "야간 지배인: 복도에서 누가 천천히 걷는 소리가 난다. 뛰면 들킨다. 하역장 출입 카드는 서랍에 넣어 두었다.",
    ),
    (
        "kitchen_memo",
        "kitchen_note",
        "주방: 하역장 문은 뒷문 밖입니다. 출입 카드가 있어야 주방 문이 열립니다.",
    ),
]
# Dim emergency lights under the ceiling: the corridor's corners, the lobby and the loading dock.
EMERGENCY_LIGHTS = [
    ("EmergencyLightNorthWest", (-13.0, -5.0)),
    ("EmergencyLightNorthEast", (13.0, -5.0)),
    ("EmergencyLightSouthWest", (-13.0, 5.0)),
    ("EmergencyLightSouthEast", (13.0, 5.0)),
    ("EmergencyLightLobby", (-4.0, 9.0)),
]
# How each kind of room rings (world::ReverbZoneComponent): a reverb prefab and its decay and loudness. The corridor's
# zone covers the whole hotel, so a room's own smaller zone wins inside it; the yard outside is dry.
REVERBS = {
    "reverb_room": {"decay_sec": 0.6, "wet_db": -16.0},
    "reverb_tiled": {"decay_sec": 1.1, "wet_db": -12.0},
    "reverb_corridor": {"decay_sec": 1.6, "wet_db": -12.0},
}
TILED_ROOMS = {"Kitchen", "Laundry"}
CORRIDOR_ZONE = ((-18.0, 18.0), (-10.0, 10.0))
# Sounds of places (world::AmbientSoundComponent): name, prefab, position on the floor and height.
AMBIENT_SOUNDS = [
    ("KitchenFridge", "fridge_hum", (-17.4, 4.5), 0.9),
    ("LaundryDrip", "dripping_pipe", (17.4, -5.0), 2.2),
]
# Wardrobes to hide in: name, the center of the inside on the floor and the direction its door faces (into its room);
# each stands with its back to a room wall. Inside they are 1 m wide, 0.9 m deep and as tall as a door.
WARDROBES = [
    ("Wardrobe101", (-15.0, 9.4), "-z"),
    ("Wardrobe102", (15.0, 9.4), "-z"),
    ("WardrobeLinen", (10.0, -3.4), "+z"),
    ("WardrobeSecurity", (15.0, -9.4), "+z"),
]
WARDROBE_INSIDE_M = (DOOR_WIDTH_M, DOOR_HEIGHT_M, 0.9)
WARDROBE_BOARD_M = 0.05
PLAYER_START = (0.0, 9.0)
# The chaser appears in the east corridor, facing west, when the first key is picked up.
CHASER_START = (13.0, 0.0)
# The chaser's patrol: round the ring corridor's corners, each stop linking the next (Chaser.cpp walks them in a loop).
CHASER_PATROL = [(13.0, -5.0), (-13.0, -5.0), (-13.0, 5.0), (13.0, 5.0)]
# The exit: the loading-dock yard past the kitchen's back door.
EXIT_ZONE_CENTER = (-20.0, 1.5, 3.0)
EXIT_ZONE_HALF_EXTENTS = (1.8, 1.5, 2.8)
CEILING_EXTENT = ((-18.0, 18.0), (-10.0, 10.0))
FLOOR_EXTENT = ((-22.0, 18.0), (-10.0, 10.0))


def sound(name):
    """A sound cue of scripts/generate_horror_sample_sounds.py."""
    return f"game://audio/{name}.soundcue.json"


def make_uuid(name):
    return str(uuid.uuid5(UUID_NAMESPACE, name))


def transform(position=(0.0, 0.0, 0.0), rotation=None, scale=(1.0, 1.0, 1.0)):
    return {
        "position": [round(value, 4) for value in position],
        "rotation": rotation or IDENTITY,
        "scale": [round(value, 4) for value in scale],
    }


def box_collider(half_extents=(0.5, 0.5, 0.5), local_offset=(0.0, 0.0, 0.0), surface="Concrete"):
    return {
        "enabled": True,
        "half_extents": list(half_extents),
        "local_offset": list(local_offset),
        "shape": "Box",
        "surface": surface,
    }


def box_mesh(tint, cast_shadows=True):
    return {
        "MaterialOverride": {"tint_color": tint},
        "Mesh": {"cast_shadows": cast_shadows, "mesh_asset_path": "engine://primitives/box"},
    }


def prefab_document(scene_name, entities):
    return {
        "required_game_module": "horror_sample",
        "scene_name": scene_name,
        "schema_version": 5,
        "entities": entities,
    }


def entity(name, components, prefab_name=None):
    return {"name": name, "uuid": make_uuid(f"{prefab_name or 'scene'}/{name}"), "components": components}


def static_box_prefab(name, tint, surface="Concrete"):
    """A static unit box (collider and mesh) that the scene sizes with its Transform scale."""
    components = {"Collider": box_collider(surface=surface), "Transform": transform()}
    components.update(box_mesh(tint))
    return prefab_document(name, [entity(name, components, name)])


def door_prefab(name, required_key, tint, noise_range_m=10.0):
    """A hinged door: the root (origin on the hinge) is a kinematic mover with the collider and the game's Door; the
    panel mesh is its child."""
    half_width = DOOR_WIDTH_M / 2.0
    half_height = DOOR_HEIGHT_M / 2.0
    root = entity(
        "Door",
        {
            "Collider": box_collider(
                (half_width, half_height, DOOR_THICKNESS_M / 2.0), (half_width, half_height, 0.0), "Wood"
            ),
            "Door": {
                "close_sound": sound("door_close"),
                "locked_sound": sound("door_locked"),
                "noise_range_m": noise_range_m,
                "open_angle_deg": 100.0,
                "open_sound": sound("door_open"),
                "required_key": required_key,
            },
            "Interactable": {"max_distance_m": 2.5, "prompt": "prompt.door"},
            "KinematicMover": {"move_duration_sec": 0.8},
            "RigidBody": {"layer": "DynamicProp", "motion_kind": "Kinematic"},
            "Transform": transform(),
        },
        name,
    )
    panel_components = {
        "ChildOf": {"parent": root["uuid"]},
        "Transform": transform((half_width, half_height, 0.0), scale=(DOOR_WIDTH_M, DOOR_HEIGHT_M, DOOR_THICKNESS_M)),
    }
    panel_components.update(box_mesh(tint))
    return prefab_document(name, [root, entity("DoorPanel", panel_components, name)])


def key_prefab(name, key, prompt, tint):
    """An item lying on a table: a small static collider (easy to aim at) with the game's KeyPickup, and its mesh as a
    child."""
    root = entity(
        "KeyItem",
        {
            "Collider": box_collider((0.15, 0.05, 0.15), (0.0, 0.05, 0.0), "Metal"),
            "Interactable": {"max_distance_m": 2.0, "prompt": prompt},
            "KeyPickup": {"key": key, "pick_up_sound": sound("key_pickup")},
            "Transform": transform(),
        },
        name,
    )
    mesh_components = {
        "ChildOf": {"parent": root["uuid"]},
        "Transform": transform((0.0, 0.015, 0.0), scale=(0.12, 0.03, 0.06)),
    }
    mesh_components.update(box_mesh(tint))
    return prefab_document(name, [root, entity("KeyMesh", mesh_components, name)])


def memo_prefab(name, memo, text):
    """A note lying on a table: a thin static collider (easy to aim at) with the game's Memo, and its mesh as a
    child."""
    root = entity(
        "MemoItem",
        {
            "Collider": box_collider((0.15, 0.03, 0.2), (0.0, 0.03, 0.0), "Wood"),
            "Interactable": {"max_distance_m": 2.0, "prompt": "prompt.read_memo"},
            "Memo": {"memo": memo, "read_sound": sound("paper"), "text": text},
            "Transform": transform(),
        },
        name,
    )
    mesh_components = {
        "ChildOf": {"parent": root["uuid"]},
        "Transform": transform((0.0, 0.003, 0.0), scale=(0.21, 0.006, 0.297)),
    }
    mesh_components.update(box_mesh([0.86, 0.84, 0.76, 1.0]))
    return prefab_document(name, [root, entity("MemoMesh", mesh_components, name)])


def drawer_prefab(name, contents, tint):
    """A drawer under a table top: a kinematic mover whose origin is the middle of its top face, facing its local -Z,
    with what lies in it (Drawers.h)."""
    width, height, depth = DRAWER_SIZE_M
    root = entity(
        "Drawer",
        {
            "Collider": box_collider((width / 2.0, height / 2.0, depth / 2.0), (0.0, -height / 2.0, 0.0), "Wood"),
            "Drawer": {
                "contents": f"game://prefabs/{PREFAB_FOLDER}/{contents}.prefab.json",
                "open_distance_m": 0.4,
                "slide_sound": sound("drawer_slide"),
            },
            "Interactable": {"max_distance_m": 2.5, "prompt": "prompt.drawer"},
            "KinematicMover": {"move_duration_sec": 0.5},
            "RigidBody": {"layer": "DynamicProp", "motion_kind": "Kinematic"},
            "Transform": transform(),
        },
        name,
    )
    box_components = {
        "ChildOf": {"parent": root["uuid"]},
        "Transform": transform((0.0, -height / 2.0, 0.0), scale=DRAWER_SIZE_M),
    }
    box_components.update(box_mesh(tint))
    return prefab_document(name, [root, entity("DrawerBox", box_components, name)])


def make_prefabs():
    concrete = [0.55, 0.54, 0.52, 1.0]
    prefabs = {
        "wall": static_box_prefab("wall", [0.62, 0.6, 0.56, 1.0]),
        "ceiling": static_box_prefab("ceiling", [0.4, 0.4, 0.4, 1.0]),
        "table": static_box_prefab("table", [0.36, 0.25, 0.17, 1.0], "Wood"),
        "door": door_prefab("door", "", [0.45, 0.33, 0.22, 1.0]),
        "wardrobe_door": door_prefab("wardrobe_door", "", [0.3, 0.22, 0.15, 1.0], noise_range_m=6.0),
        "wardrobe_board": static_box_prefab("wardrobe_board", [0.3, 0.22, 0.15, 1.0], "Wood"),
        "office_door": door_prefab("office_door", "office_key", [0.42, 0.16, 0.12, 1.0]),
        "kitchen_door": door_prefab("kitchen_door", "access_card", [0.25, 0.32, 0.42, 1.0]),
        "office_key": key_prefab("office_key", "office_key", "prompt.take_office_key", [0.85, 0.68, 0.22, 1.0]),
        "access_card": key_prefab("access_card", "access_card", "prompt.take_access_card", [0.2, 0.55, 0.9, 1.0]),
        "office_drawer": drawer_prefab("office_drawer", "access_card", [0.3, 0.2, 0.13, 1.0]),
        "player_start": prefab_document(
            "player_start", [entity("PlayerStart", {"PlayerStart": {}, "Transform": transform()}, "player_start")]
        ),
    }
    floor = entity(
        "Floor",
        {
            "Collider": box_collider(local_offset=(0.0, -0.5, 0.0)),
            "MaterialOverride": {
                "material_asset_path": "engine://materials/checker",
                "tint_color": concrete,
                "uv_scale": [20.0, 10.0],
            },
            "Mesh": {"cast_shadows": True, "mesh_asset_path": "engine://primitives/plane"},
            "Transform": transform(),
        },
        "floor",
    )
    for prefab, memo, text in MEMOS:
        prefabs[prefab] = memo_prefab(prefab, memo, text)
    prefabs["floor"] = prefab_document("floor", [floor])
    night = entity(
        "Night",
        {
            # Moonlight for the loading dock; indoors the ceiling shades it and the sky's ambient light is too weak to
            # see by, so the flashlight and the emergency lights carry the rooms.
            "DirectionalLight": {
                "color": [0.7, 0.78, 1.0],
                "illuminance_lux": 0.3,
                "shadow_cascade_count": 2,
                "shadow_max_distance_m": 40.0,
            },
            "Environment": {
                "ground_color": [0.02, 0.02, 0.02],
                "sky_horizon_color": [0.08, 0.1, 0.16],
                "sky_luminance_nits": 0.02,
                "sky_zenith_color": [0.02, 0.03, 0.08],
            },
            "Transform": transform(),
        },
        "night",
    )
    prefabs["night"] = prefab_document("night", [night])
    emergency_light = entity(
        "EmergencyLight",
        {
            "PointLight": {"cast_shadows": True, "color": [1.0, 0.42, 0.3], "intensity_lm": 150.0, "range_m": 7.0},
            "Transform": transform(),
        },
        "emergency_light",
    )
    prefabs["emergency_light"] = prefab_document("emergency_light", [emergency_light])
    camera = entity(
        "PlayerCamera",
        {
            "Camera": {"is_active": True},
            "Exposure": {"ev100": 4.5},
            "FirstPersonCamera": {"enabled": True, "eye_offset_m": [0.0, 1.6, 0.0], "lock_mouse": True},
            "Projection": {"far_plane_m": 120.0, "fov_y_deg": 75.0, "near_plane_m": 0.05},
            "Transform": transform(),
        },
        "player_camera",
    )
    prefabs["player_camera"] = prefab_document("player_camera", [camera])
    flashlight = entity(
        "Flashlight",
        {
            "SpotLight": {
                "cast_shadows": True,
                "color": [1.0, 0.95, 0.86],
                "inner_cone_deg": 10.0,
                "intensity_lm": 1200.0,
                "outer_cone_deg": 26.0,
                "range_m": 20.0,
            },
            "Transform": transform(),
        },
        "flashlight",
    )
    prefabs["flashlight"] = prefab_document("flashlight", [flashlight])
    # A reverb zone's box is a unit cube that the scene instance scales to its room.
    for name, values in REVERBS.items():
        prefabs[name] = prefab_document(
            name,
            [
                entity(
                    "ReverbZone",
                    {"ReverbZone": {"half_extents_m": [0.5, 0.5, 0.5], **values}, "Transform": transform()},
                    name,
                )
            ],
        )
    prefabs["fridge_hum"] = prefab_document(
        "fridge_hum",
        [
            entity(
                "FridgeHum",
                {"AmbientSound": {"cue": sound("fridge_hum"), "looping": True}, "Transform": transform()},
                "fridge_hum",
            )
        ],
    )
    prefabs["dripping_pipe"] = prefab_document(
        "dripping_pipe",
        [
            entity(
                "DrippingPipe",
                {
                    "AmbientSound": {
                        "cue": sound("drip"),
                        "looping": False,
                        "max_interval_sec": 7.0,
                        "min_interval_sec": 2.0,
                    },
                    "Transform": transform(),
                },
                "dripping_pipe",
            )
        ],
    )
    prefabs["chaser_start"] = prefab_document(
        "chaser_start", [entity("ChaserStart", {"ChaserStart": {}, "Transform": transform()}, "chaser_start")]
    )
    prefabs["chaser_patrol_point"] = prefab_document(
        "chaser_patrol_point",
        [entity("ChaserPatrolPoint", {"ChaserPatrolPoint": {}, "Transform": transform()}, "chaser_patrol_point")],
    )
    inside_width, inside_height, inside_depth = WARDROBE_INSIDE_M
    prefabs["hiding_spot"] = prefab_document(
        "hiding_spot",
        [
            entity(
                "HidingSpot",
                {
                    # A little smaller than the inside, so a chaser standing at the open door is not in it.
                    "Collider": box_collider(
                        (inside_width / 2.0 - 0.05, inside_height / 2.0, inside_depth / 2.0 - 0.05),
                        (0.0, inside_height / 2.0, 0.0),
                    ),
                    "HidingSpot": {"front_m": 1.8, "open_reach_m": 2.2},
                    "Sensor": {},
                    "Transform": transform(),
                },
                "hiding_spot",
            )
        ],
    )
    prefabs["exit_zone"] = prefab_document(
        "exit_zone",
        [
            entity(
                "ExitZone",
                {
                    "Collider": box_collider(EXIT_ZONE_HALF_EXTENTS),
                    "ExitZone": {"title_timer": {"duration_sec": 4.0}},
                    "Sensor": {},
                    "Transform": transform(),
                },
                "exit_zone",
            )
        ],
    )
    return prefabs


def openings_on(line):
    return sorted(center for _, door_line, center, _, _ in DOORS if door_line == line)


def wall_boxes(line, extent):
    """(center, size) boxes of one wall line: the pieces between door openings and a lintel over each opening."""
    axis, value = line
    start = extent[0] - WALL_THICKNESS_M / 2.0
    end = extent[1] + WALL_THICKNESS_M / 2.0
    pieces = []
    cursor = start
    for center in openings_on(line):
        if not extent[0] < center < extent[1]:
            continue
        opening_start = center - DOOR_OPENING_WIDTH_M / 2.0
        opening_end = center + DOOR_OPENING_WIDTH_M / 2.0
        pieces.append((cursor, opening_start, 0.0, WALL_HEIGHT_M))
        pieces.append((opening_start, opening_end, DOOR_HEIGHT_M, WALL_HEIGHT_M))
        cursor = opening_end
    pieces.append((cursor, end, 0.0, WALL_HEIGHT_M))
    boxes = []
    for along_start, along_end, bottom, top in pieces:
        length = along_end - along_start
        if length <= 0.0:
            continue
        along_center = (along_start + along_end) / 2.0
        height = top - bottom
        if axis == "z":
            boxes.append(((along_center, bottom + height / 2.0, value), (length, height, WALL_THICKNESS_M)))
        else:
            boxes.append(((value, bottom + height / 2.0, along_center), (WALL_THICKNESS_M, height, length)))
    return boxes


def instance(name, prefab, position=(0.0, 0.0, 0.0), rotation=None, scale=(1.0, 1.0, 1.0), parent=None):
    components = {
        "Prefab": {"path": f"game://prefabs/{PREFAB_FOLDER}/{prefab}.prefab.json"},
        "Transform": transform(position, rotation, scale),
    }
    if parent is not None:
        components["ChildOf"] = {"parent": parent}
    return {"name": name, "uuid": make_uuid(f"scene/{name}"), "components": components}


def door_instance(name, line, center, swing, prefab):
    axis, value = line
    panel_x, panel_z = DOOR_PANEL_DIRECTIONS[swing]
    hinge_offset = -DOOR_WIDTH_M / 2.0
    if axis == "z":
        position = (center + panel_x * hinge_offset, 0.0, value)
    else:
        position = (value, 0.0, center + panel_z * hinge_offset)
    return instance(name, prefab, position, DOOR_ROTATIONS[swing])


def wardrobe_instances(name, center, facing):
    """A wardrobe: boards on its back, sides and top, a door on its front swinging out into the room, and the hiding
    spot (a sensor) filling its inside, which knows its door."""
    x, z = center
    width, height, depth = WARDROBE_INSIDE_M
    board = WARDROBE_BOARD_M
    front = 1.0 if facing == "+z" else -1.0
    boards = [
        ("Back", (x, height / 2.0, z - front * (depth + board) / 2.0), (width + 2.0 * board, height, board)),
        ("Left", (x - (width + board) / 2.0, height / 2.0, z), (board, height, depth)),
        ("Right", (x + (width + board) / 2.0, height / 2.0, z), (board, height, depth)),
        ("Top", (x, height + board / 2.0, z), (width + 2.0 * board, board, depth + board)),
    ]
    entities = [instance(f"{name}{part}", "wardrobe_board", position, scale=size) for part, position, size in boards]
    door = door_instance(f"{name}Door", ("z", z + front * depth / 2.0), x, facing, "wardrobe_door")
    # The spot faces out through its door: identity faces -Z.
    spot = instance(f"{name}Inside", "hiding_spot", (x, 0.0, z), IDENTITY if facing == "-z" else [0.0, 0.0, 1.0, 0.0])
    spot["components"]["HidingSpot"] = {"door": door["uuid"]}
    return entities + [door, spot]


def make_scene():
    entities = [instance("Night", "night")]
    (floor_x0, floor_x1), (floor_z0, floor_z1) = FLOOR_EXTENT
    entities.append(
        instance(
            "Floor",
            "floor",
            ((floor_x0 + floor_x1) / 2.0, 0.0, (floor_z0 + floor_z1) / 2.0),
            scale=(floor_x1 - floor_x0, 1.0, floor_z1 - floor_z0),
        )
    )
    (ceiling_x0, ceiling_x1), (ceiling_z0, ceiling_z1) = CEILING_EXTENT
    entities.append(
        instance(
            "Ceiling",
            "ceiling",
            ((ceiling_x0 + ceiling_x1) / 2.0, WALL_HEIGHT_M + 0.1, (ceiling_z0 + ceiling_z1) / 2.0),
            scale=(ceiling_x1 - ceiling_x0 + WALL_THICKNESS_M, 0.2, ceiling_z1 - ceiling_z0 + WALL_THICKNESS_M),
        )
    )
    camera = instance("PlayerCamera", "player_camera", (PLAYER_START[0], 1.6, PLAYER_START[1]))
    entities.append(camera)
    # The flashlight rides on the camera, a little right of and below the eye, so its shadows show.
    entities.append(instance("Flashlight", "flashlight", (0.18, -0.12, 0.0), parent=camera["uuid"]))
    # The player starts in the lobby facing north, toward the corridor (yaw 0 faces -Z).
    entities.append(instance("PlayerStart", "player_start", (PLAYER_START[0], 0.0, PLAYER_START[1])))
    for index, (line, extent) in enumerate(WALLS):
        for piece, (center, size) in enumerate(wall_boxes(line, extent)):
            entities.append(instance(f"Wall{index:02d}_{piece}", "wall", center, scale=size))
    for name, line, center, swing, prefab in DOORS:
        entities.append(door_instance(name, line, center, swing, prefab))
    table_width, table_height, table_depth = TABLE_SIZE_M
    for name, (x, z), items in TABLES:
        entities.append(
            instance(name, "table", (x, table_height / 2.0, z), scale=(table_width, table_height, table_depth))
        )
        for item, offset in items:
            entities.append(instance(f"{item.title().replace('_', '')}Item", item, (x + offset, table_height, z)))
    # Yaw -90 degrees turns the drawer's front (-Z) toward +X; its front stands a little out of the desk's east side.
    drawer_depth = DRAWER_SIZE_M[2]
    entities.append(
        instance(
            "OfficeDrawer",
            "office_drawer",
            (OFFICE_DRAWER_FRONT_X - drawer_depth / 2.0, table_height - 0.1, -8.0),
            DOOR_ROTATIONS["+x"],
        )
    )
    # Yaw +90 degrees turns the marker's forward (-Z) toward -X, down the corridor.
    entities.append(
        instance("ChaserStart", "chaser_start", (CHASER_START[0], 0.0, CHASER_START[1]), DOOR_ROTATIONS["-x"])
    )
    patrol = [
        instance(f"ChaserPatrolPoint{index}", "chaser_patrol_point", (x, 0.0, z))
        for index, (x, z) in enumerate(CHASER_PATROL)
    ]
    for index, point in enumerate(patrol):
        point["components"]["ChaserPatrolPoint"] = {"next": patrol[(index + 1) % len(patrol)]["uuid"]}
    entities.extend(patrol)
    for name, center, facing in WARDROBES:
        entities.extend(wardrobe_instances(name, center, facing))
    entities.append(instance("ExitZone", "exit_zone", EXIT_ZONE_CENTER))
    for name, (x, z) in EMERGENCY_LIGHTS:
        entities.append(instance(name, "emergency_light", (x, WALL_HEIGHT_M - 0.3, z)))
    for name, (x_range, z_range) in [(room, (xs, zs)) for room, xs, zs in ROOMS] + [("Corridor", CORRIDOR_ZONE)]:
        prefab = "reverb_corridor" if name == "Corridor" else ("reverb_tiled" if name in TILED_ROOMS else "reverb_room")
        center = ((x_range[0] + x_range[1]) / 2.0, WALL_HEIGHT_M / 2.0, (z_range[0] + z_range[1]) / 2.0)
        size = (float(x_range[1] - x_range[0]), WALL_HEIGHT_M, float(z_range[1] - z_range[0]))
        entities.append(instance(f"{name}Reverb", prefab, center, scale=size))
    for name, prefab, (x, z), height in AMBIENT_SOUNDS:
        entities.append(instance(name, prefab, (x, height, z)))
    return {
        "required_game_module": "horror_sample",
        "scene_name": "horror_sample",
        "schema_version": 5,
        "entities": entities,
    }


def write_json(path, document):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    write_canonical(path, document)


def make_character_prefab():
    """The character a joining player steers (Players.cpp): an invisible first-person capsule that walks at 2 m/s and
    runs at 4.5 m/s, uses interactables, carries keys and remembers the memos it read. The chaser sees it and hears it
    run (Noises.cpp)."""
    character = entity(
        "HorrorCharacter",
        {
            "CharacterController": {"enabled": True, "sprint_speed_mps": 4.5, "walk_speed_mps": 2.0},
            "CharacterMoveInput": {},
            "Interactor": {},
            "KeyRing": {},
            "MemoLog": {},
            "Perceivable": {},
            "RunningNoise": {"min_speed_mps": 3.0, "range_m": 12.0},
            "Transform": transform(),
        },
        "horror_character",
    )
    return prefab_document("horror_character", [character])


def make_chaser_prefab():
    """The chaser's body, which the game spawns at the ChaserStart marker (Chaser.cpp): the engine's standard
    mannequin on the humanoid locomotion graph, a character that walks the navigation mesh where its controller
    (make_chaser_controller_prefab) sends it. It sees 15 m in a 90 degree cone and hears noises (halved by every wall
    between)."""
    chaser = entity(
        "Chaser",
        {
            "AnimationGraphPlayer": {"graph": "engine://animation_graphs/humanoid_blend_space.animgraph.json"},
            "Animator": {"playing": True},
            "CharacterController": {
                "enabled": True,
                "ground_acceleration_mps2": 12.0,
                "ground_deceleration_mps2": 13.0,
            },
            "CharacterMoveInput": {},
            "FootstepSound": {"cue": sound("footstep")},
            "Mesh": {"cast_shadows": True, "mesh_asset_path": "engine://models/ual_mannequin/mesh_0"},
            "NavigationAgent": {},
            "Perception": {
                "eye_height_m": 1.6,
                "hearing_threshold_fraction": 0.1,
                "sight_half_angle_deg": 45.0,
                "sight_range_m": 15.0,
                "wall_pass_fraction": 0.5,
            },
            "SkinnedMesh": {
                "avatar_asset_path": "engine://models/ual_mannequin/avatar",
                "skeleton_asset_path": "engine://models/ual_mannequin/skeleton",
            },
            "Transform": transform(),
        },
        "chaser",
    )
    return prefab_document("chaser", [chaser])


def make_chaser_controller_prefab():
    """The chaser's AI controller, spawned with its body (Chaser.cpp points AiController.controlled at it): its
    behavior (patrol, chase, search) runs on what the body perceives, and its Chaser values say how fast the body
    walks in each state and how near it catches."""
    controller = entity(
        "ChaserController",
        {
            "AiController": {},
            "Behavior": {"behavior": "game://behaviors/chaser.behavior.json"},
            "Chaser": {
                "catch_distance_m": 1.2,
                "chase_speed_mps": 1.9,
                "patrol_speed_mps": 1.2,
                "restart_timer": {"duration_sec": 2.0},
            },
        },
        "chaser_controller",
    )
    return prefab_document("chaser_controller", [controller])


def main():
    write_json(os.path.join(GAME_CONTENT, "prefabs", "horror_character.prefab.json"), make_character_prefab())
    write_json(os.path.join(GAME_CONTENT, "prefabs", "chaser.prefab.json"), make_chaser_prefab())
    write_json(os.path.join(GAME_CONTENT, "prefabs", "chaser_controller.prefab.json"), make_chaser_controller_prefab())
    prefab_root = os.path.join(GAME_CONTENT, "prefabs", PREFAB_FOLDER)
    for name, document in make_prefabs().items():
        write_json(os.path.join(prefab_root, f"{name}.prefab.json"), document)
    write_json(os.path.join(GAME_CONTENT, "scenes", "horror_sample.scene.json"), make_scene())
    print(f"wrote {len(ROOMS)} rooms, {len(DOORS)} doors into {os.path.relpath(GAME_CONTENT, ROOT)}")


if __name__ == "__main__":
    main()
