"""Requests about materials, effects, humanoid bones, playtests, captures and imports, with the files they need."""

import hashlib
import io
import json
import random
import shutil
import struct
import subprocess
import zlib
from pathlib import Path
from typing import Any

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
PREPARED = ROOT / "scratch/compare/agent/content"

Request = tuple[str, dict]

MODELS = {"toon_test_kit": "toon_test_kit.gltf", "ual_mannequin": "ual_mannequin.glb"}
KIT = "engine://models/toon_test_kit/toon_test_kit.gltf"
PAINT = "engine://models/toon_test_kit/paint.material.json"
MANNEQUIN = "engine://models/ual_mannequin/ual_mannequin.glb"
SPARKS = "engine://particles/sparks.particle.json"
YARD = "engine://scenes/yard.scene.json"

MEANT = {
    r"\.Performance\b|Ms$": "measured",
    r"\.CurrentBuild\.": "the two programs are different builds",
    r"\.Schema\.\w+\.title$": "says the name of the entry again",
}


def prepare() -> None:
    """Cooks the models once, for both engines."""
    if PREPARED.exists():
        return
    for folder in MODELS:
        shutil.copytree(ROOT / "content/models" / folder, PREPARED / "models" / folder)
    paint = {"SchemaVersion": 1, "BaseColor": [0.5, 0.1, 0.1, 1], "Roughness": 0.3}
    (PREPARED / "models/toon_test_kit/paint.material.json").write_text(json.dumps(paint))
    for file in (*(f"{folder}/{file}" for folder, file in MODELS.items()), "toon_test_kit/paint.material.json"):
        cook = [str(ROOT / "target/debug/plana_cooker"), "--input", str(PREPARED / "models" / file)]
        cook += ["--output", str(PREPARED / "cooked"), "--prefix", f"engine://models/{file}"]
        subprocess.run(cook, check=True, capture_output=True)


def png(pixels: list[list[tuple[int, int, int]]], metadata: dict | None) -> bytes:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    rows = b"".join(b"\0" + b"".join(bytes((*pixel, 255)) for pixel in row) for row in pixels)
    text = b"" if metadata is None else chunk(b"iTXt", b"plana_capture\0\0\0\0\0" + json.dumps(metadata).encode())
    header = struct.pack(">IIBBBBB", len(pixels[0]), len(pixels), 8, 6, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + text + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")
    )


def capture_metadata(**changes: Any) -> dict:
    camera = {"Position": [0, 1, 5], "Forward": [0, 0, -1], "Up": [0, 1, 0], "Orthographic": False, "FovYDeg": 60}
    return {
        "Version": 2,
        "Build": {"Commit": "abc", "Dirty": False, "Config": "Debug"},
        "GameModule": "",
        "Scene": YARD,
        "UnsavedSceneEditEntities": 1,
        "MaterialOverrides": 2,
        "Frame": 9,
        "SimTick": 9,
        "RandomSeed": 1,
        "FixedTickHz": 60,
        "SimPaused": False,
        "TimeSec": 0.15,
        "DrawnCamera": camera,
        "Camera": None,
        "Sequences": [{"Uuid": "nonsense"}],
        "Tuning": {"render": {"VisualizationMode": "Lit"}, "debug_draw": {"Cameras": True}},
    } | changes


def playtest(*steps: dict, goal: Any = 1) -> dict:
    count = {"Tool": "world_query", "Params": {"Name": "Mover"}, "Path": "/Returned", "Equals": goal}
    return {"SchemaVersion": 1, "Scene": YARD, "Title": "The mover", "Steps": list(steps), "Goal": [count]}


def files() -> dict[str, bytes]:
    gray = [[(100, 100, 100)] * 160 for _ in range(80)]
    marked = [
        [(220, 40, 40) if 40 <= x < 70 and 20 <= y < 30 else pixel for x, pixel in enumerate(row)]
        for y, row in enumerate(gray)
    ]
    sprite = {"Type": "Sprite", "BlendMode": "Additive", "EmissiveNits": 500}
    first_values = [
        {"Type": "Lifetime", "Sec": 0.5},
        {"Type": "ConeVelocity", "HalfAngleDeg": 20, "SpeedMps": 2},
        {"Type": "Size", "M": 0.2},
    ]
    sparks = [
        {"Name": "sparks", "MaxParticles": 64, "Spawn": {"RatePerSec": 60}, "Init": first_values, "Render": sprite},
        {
            "Name": "smoke",
            "Spawn": {"RatePerSec": 10},
            "Init": [first_values[0], first_values[2]],
            "Render": {"Type": "Sprite"},
        },
    ]
    wait = {
        "Tool": "entity_inspect",
        "Params": {"Uuid": "Mover"},
        "Path": "/Components/Transform/Position/0",
        "AtLeast": 0.5,
    }
    texts = {
        "particles/sparks.particle.json": {"SchemaVersion": 1, "Emitters": sparks},
        "playtests/good.playtest.json": playtest(
            {"Do": "Step", "DurationSec": 0.25, "Label": "wait"}, {"Do": "WaitUntil", "MaxSec": 2, "Check": wait}
        ),
        "playtests/missed.playtest.json": playtest({"Do": "Step", "DurationSec": 0.1}, goal=2),
        "playtests/late.playtest.json": playtest({"Do": "WaitUntil", "MaxSec": 0.2, "Check": wait}),
        "playtests/wrong.playtest.json": playtest({"Do": "Fly", "DurationSec": 0.1}),
        "playtests/unknown.playtest.json": playtest({"Do": "Step", "DurationSec": 0.1, "Speed": 2}),
        "playtests/player.playtest.json": playtest({"Do": "MoveTo", "MaxSec": 1, "Position": [0, 0, 0]}),
        "playtests/tool.playtest.json": playtest(
            {"Do": "WaitUntil", "MaxSec": 0.1, "Check": wait | {"Tool": "nothing"}}
        ),
    }
    pictures = {
        "before.png": png(gray, capture_metadata()),
        "after.png": png(marked, capture_metadata()),
        "same.png": png(gray, capture_metadata()),
        "later.png": png(marked, capture_metadata(SimTick=12, TimeSec=0.2)),
        "other_scene.png": png(marked, capture_metadata(Scene="engine://scenes/none.scene.json")),
        "wide.png": png([[*row, *row] for row in gray], capture_metadata()),
        "old.png": png(gray, capture_metadata(Version=1)),
        "plain.png": png(gray, None),
        "broken.png": b"\x89PNG\r\n\x1a\nnothing",
    }
    door = {
        "asset": {"version": "2.0"},
        "buffers": [{"uri": "door.bin", "byteLength": 4}],
        "images": [{"uri": "wood.png"}],
    }
    wav = b"RIFF" + struct.pack("<I", 36 + 9600) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 1, 48000, 96000, 2, 16)
    sources = {
        "sources/Blip Sound.wav": wav + b"data" + struct.pack("<I", 9600) + b"\0\1" * 4800,
        "sources/music.ogg": b"OggS",
        "sources/door.gltf": json.dumps(door).encode(),
        "sources/Red.png": png([[(255, 0, 0)] * 8] * 8, None),
        "sources/not_a.png": b"nothing",
    }
    found = {f"content/{path}": json.dumps(value).encode() for path, value in texts.items()}
    return found | {f"capture/{name}": data for name, data in pictures.items()} | sources


def write_files(folder: Path) -> None:
    shutil.copytree(PREPARED, folder / "content", dirs_exist_ok=True)
    (folder / "game").mkdir()
    for path, data in files().items():
        file = folder / path
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_bytes(data)


def as_json_text(file: Path) -> str:
    """A file that is no JSON is told apart by its bytes, and a picture by its pixels: engines pack them their way."""
    if file.suffix == ".json":
        return file.read_text(errors="replace")
    data = file.read_bytes()
    size = None
    if file.suffix == ".png":
        try:
            with Image.open(io.BytesIO(data)) as picture:
                data, size = picture.convert("RGBA").tobytes(), picture.size
        except OSError:
            pass
    return json.dumps({"Size": size, "Hash": hashlib.sha256(data).hexdigest()})


def for_cpp(name: str, params: dict) -> Request:
    renamed = {"material_patch": {"Patch": "Fields"}, "material_inspect": {"Path": "Target"}}.get(name, {})
    params = {renamed.get(key, key): value for key, value in params.items()}
    return {"humanoid_set_bones": "humanoid_save"}.get(name, name), params


def material_patch(chance: random.Random) -> dict:
    one_of = lambda *values: chance.choice(values)  # noqa: E731
    fields = {
        "BaseColor": one_of([0.5, 0.25, 1, 1], [1, 0, 0], [2, 0, 0, 1], None),
        "Role": one_of("Hair", "Cloth", "Skin", "Tail", 1),
        "ShadingModel": one_of("Toon", "Lit", "Pbr"),
        "AlphaMode": one_of("Opaque", "Mask", "Blend"),
        "Roughness": one_of(0, 0.5, 1, 7, "rough"),
        "Metallic": one_of(0, 1, -3),
        "EmissiveNits": one_of([0, 0, 0], [100, 0, 2.5]),
        "Outline": one_of(True, False, 0),
        "OutlineWidthScale": one_of(0.5, 2),
        "Clearcoat": one_of([0.5, 0.1], [1]),
        "NoSuchField": 1,
    }
    count = one_of(1, 1, 2, 3)
    names = chance.sample(list(fields), count, counts=[6] * 10 + [1])
    return {name: fields[name] for name in names}


def particle_patch(chance: random.Random) -> dict:
    one_of = lambda *values: chance.choice(values)  # noqa: E731
    changes = [
        {"Spawn": {"RatePerSec": one_of(1, 120, -5, "fast")}},
        {"MaxParticles": one_of(1, 1000, 0)},
        {"Init": {"Size": {"M": one_of(0.1, {"Random": [0.1, 0.5]}, {"Random": [1]})}}},
        {"Init": {"Lifetime": one_of({"Sec": 2}, None, {"Sec": 0})}},
        {"Init": {"Rotation": one_of({"AngleDeg": 5, "SpeedDegPerSec": 1}, {}, None)}},
        {"Init": {"Nothing": {}}},
        {
            "Render": one_of(
                {"Type": "Light"}, {"BlendMode": "AlphaBlend"}, {"Type": "Ribbon"}, {"Type": "Mesh"}, {"Type": "Fog"}
            )
        },
        {"Render": {"Texture": one_of("engine://particles/textures/none.png", "")}},
        {"Update": one_of({"Drag": {"PerSec": 1}}, {"Acceleration": {"Mps2": [0, -9.8, 0]}}, {"ColorOverLife": {}})},
        {"NoSuchField": 1},
        {"Name": one_of("sparks", "ash")},
        {},
        None,
    ]
    emitters = {
        one_of("sparks", "smoke", "sparks", "new"): change for change in chance.sample(changes, one_of(1, 1, 2))
    }
    patch: dict = {"Emitters": emitters}
    if chance.random() < 0.15:
        patch["EmitterOrder"] = one_of(["smoke", "sparks"], ["sparks"], ["none"])
    return one_of(*[patch] * 9, {"Emiters": {}})


def random_case(seed: int, length: int) -> list[Request]:
    chance = random.Random(seed)
    steps: list[Request] = [
        ("edit_undo", {}),
        ("edit_redo", {}),
        ("edit_undo", {}),
        ("edit_history", {}),
        ("sim_step", {"Frames": 2}),
    ]
    if seed % 2:
        effect: dict = {"Path": SPARKS} if seed % 4 == 1 else {}
        requests: list[Request] = [("scene_load", {"Path": SPARKS})]
        for _ in range(length):
            requests.append(("particle_patch", {"Patch": particle_patch(chance)} | effect))
            requests.append(
                chance.choice(
                    [
                        *steps,
                        ("particle_reset", effect),
                        ("particle_play", {"OnlyEmitters": ["sparks"]}),
                        ("particle_save", effect),
                    ]
                )
            )
            requests.append(("particle_inspect", effect))
        return [*requests, ("scene_save", {})]
    requests = [("scene_load", {"Path": YARD})]
    materials = [f"{KIT}/mat_{index}" for index in (0, 2, 5)] + [PAINT]
    for _ in range(length):
        path = chance.choice(materials)
        requests.append(("material_patch", {"Path": path, "Patch": material_patch(chance)}))
        requests.append(chance.choice([*steps, ("material_reset", {"Path": path}), ("material_save", {"Path": path})]))
        requests.append(("material_inspect", {"Path": path}))
    return [*requests, ("material_reset", {}), ("material_inspect", {"Path": KIT})]


def written_cases() -> dict[str, list[Request]]:
    load: Request = ("scene_load", {"Path": YARD})
    compare = [
        {"Before": "capture/before.png", "After": f"capture/{name}.png", "Path": "capture/sheet.png"}
        for name in ("after", "same", "later", "other_scene", "wide", "plain", "none")
    ]
    captures = [f"capture/{name}.png" for name in ("before", "other_scene", "old", "plain", "broken", "none")]
    targets = ("game://models/blip", "engine://audio/blip", "game://audio/Blip", "game://audio/blip")
    imports = [("Blip Sound.wav", target) for target in targets] + [
        (name, "") for name in ("music.ogg", "door.gltf", "Red.png", "not_a.png", "none.wav")
    ]
    bones = (
        {"leftHand": "nothing"},
        {"leftPaw": "hand_l"},
        {},
        {"leftHand": 3},
        {"leftHand": "hand_r"},
        {"leftHand": ""},
        {"leftHand": None},
    )
    playtests = ("good", "missed", "late", "wrong", "unknown", "player", "tool", "none")
    return {
        "materials": [
            load,
            *(
                ("material_inspect", {"Path": path})
                for path in (KIT, f"{KIT}/mat_5", PAINT, "engine://none", "", f"{KIT}/mat_99")
            ),
            ("material_patch", {"Path": f"{KIT}/mat_99", "Patch": {"Role": "Hair"}}),
            ("material_patch", {"Path": PAINT, "Patch": {}}),
            ("material_save", {"Path": PAINT}),
            ("material_reset", {"Path": PAINT}),
            ("material_save", {"Path": "engine://none"}),
        ],
        "particles": [
            load,
            ("particle_inspect", {}),
            ("particle_inspect", {"Path": SPARKS, "IncludeSchema": True}),
            ("particle_play", {}),
            ("particle_create", {"Path": SPARKS}),
            ("particle_create", {"Path": "engine://particles/new.particle.json"}),
            ("particle_create", {"Path": "engine://particles/new.json"}),
            ("particle_save", {"Path": SPARKS, "TargetPath": "engine://particles/copy.particle.json"}),
            ("scene_load", {"Path": "engine://particles/new.particle.json"}),
            ("particle_inspect", {}),
            ("particle_play", {"OnlyEmitters": ["fog"]}),
        ],
        "humanoid": [
            ("humanoid_inspect", {"Model": MANNEQUIN, "IncludeJoints": True}),
            ("humanoid_inspect", {"Model": KIT}),
            ("humanoid_inspect", {"Model": "engine://none.glb"}),
            *(("humanoid_set_bones", {"Model": MANNEQUIN, "Bones": one}) for one in bones),
            ("humanoid_inspect", {"Model": MANNEQUIN}),
        ],
        "playtests": [("playtest_run", {"Path": f"engine://playtests/{name}.playtest.json"}) for name in playtests],
        "soak": [("playtest_run", {"Path": "engine://playtests/good.playtest.json", "Runs": 3})],
        "captures": [
            load,
            *(("capture_read", {"Path": path}) for path in captures),
            ("capture_read", {"Path": captures[0], "AtSec": 0.1}),
            *(("capture_restore", {"Path": path}) for path in captures),
            ("capture_restore", {"Path": captures[0], "LoadScene": False}),
            *(("capture_compare", one) for one in compare),
            ("capture_compare", compare[0] | {"Path": "engine://sheet.png"}),
        ],
        "imports": [
            *(
                ("asset_import", {"SourcePath": f"<folder>/sources/{name}", "Target": target})
                for name, target in imports
            ),
            ("asset_import", {"SourcePath": f"<folder>/sources/{imports[0][0]}", "Target": targets[-1]}),
            ("asset_import", {"SourcePath": "relative.wav"}),
            ("content_check", {}),
            ("content_reload", {}),
        ],
    }
