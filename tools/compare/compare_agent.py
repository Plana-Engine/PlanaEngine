"""Gives the agent commands of both engines the same requests, and compares their answers and the files they write."""

import argparse
import collections
import copy
import difflib
import json
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Any

import agent_content_cases
from engines import with_rust_libraries

ROOT = Path(__file__).resolve().parents[2]
RUST = ROOT / "target/debug/examples/agent"
RUST_ENVIRONMENT = with_rust_libraries("debug")

UUID = re.compile(r"[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}")
YARD = "engine://scenes/yard.scene.json"
LAMP = "engine://prefabs/lamp.prefab.json"
OWN = [f"018f3a10-0000-4000-8000-0000000000{number:02x}" for number in range(0xE1, 0xF9)]
POST, FIRST_LAMP, SECOND_LAMP, MOVER, *NEW = OWN
LAMP_ROOT = "3a0c6f1e-2b7d-4e59-8c14-6d2f9a0b7e31"
BULB = "8e4b1d2c-5f6a-4b7e-9d03-1c2e3f4a5b6c"

# Measured, or made by chance.
NOT_COMPARED = {"Message", "PlayedAt", "CapturedAt", "Subsystem", "RealTimeSec", "WallSec", "BytesPerSec"}

# Differences that are meant: the end of an answer's path, and why.
MEANT = {
    r"\.error\.code$": "Rust tells wrong parameters from what the engine could not do",
    r"\.MinLevels\.\w+$": "Rust names only the categories with a level of their own",
    r"\.(Initialized|InstanceName|AgentIpcPortConfigured|TimingWarmupFrames)$": "says nothing that an agent can use",
    r"\.(GraphicsActive|SceneLoading|ViewerCamera|Shader(FilesWatched|HotReloadsApplied))$": "for the renderer",
    r"\.JoltBodyId$": "Rapier has no such number",
    r"StateHash$": "the state holds other types, and leaves out TeleportSerial",
    r"\.LastSequence$": "other lines are logged",
    **agent_content_cases.MEANT,
}

MESSAGE = r"\.(message|Error)$"

Request = tuple[str, dict]


def content() -> dict[str, dict]:
    box = {"MeshAssetPath": "engine://primitives/box"}
    lamp = {"Uuid": LAMP_ROOT, "Name": "Lamp", "Components": {"Transform": {}, "Mesh": box}}
    bulb_components = {"Transform": {"Position": [0, 1, 0]}, "PointLight": {}, "ChildOf": {"Parent": LAMP_ROOT}}
    bulb = {"Uuid": BULB, "Name": "Bulb", "Components": bulb_components}

    def instance(uuid: str, x: float) -> dict:
        components = {"Transform": {"Position": [x, 0, 0]}, "Prefab": {"Path": LAMP}}
        return {"Uuid": uuid, "Name": "Lamp", "Components": components}

    body = {"GravityScale": 0, "InitialLinearVelocityMps": [1, 0, 0], "LinearDampingPerSec": 0}
    mover = {"Transform": {"Position": [0, 5, 9]}, "RigidBody": body, "Collider": {"Shape": "Sphere", "RadiusM": 0.25}}
    entities = [
        {"Uuid": POST, "Name": "Post", "Components": {"Transform": {}}},
        instance(FIRST_LAMP, 2),
        instance(SECOND_LAMP, 4),
        {"Uuid": MOVER, "Name": "Mover", "Components": mover},
    ]
    return {
        "scenes/yard.scene.json": {"SchemaVersion": 5, "SceneName": "yard", "Entities": entities},
        "prefabs/lamp.prefab.json": {"SchemaVersion": 5, "Entities": [lamp, bulb]},
    }


def for_cpp(name: str, params: dict) -> Request:
    """The request with the names that the commands have in C++."""
    params = copy.deepcopy(params)

    def rename(new: str, old: str) -> None:
        if new in params:
            params[old] = params.pop(new)

    if name == "engine_state":
        rename("Part", "Subsystem")
    elif name == "entity_patch":
        rename("Name", "SetName")
    elif name == "prefab_spawn":
        rename("Path", "Prefab")
    return agent_content_cases.for_cpp(name, params)


class Random:
    """A play of someone who edits the yard, and is wrong now and then."""

    def __init__(self, seed: int):
        self.random = random.Random(seed)
        self.uuids = [POST, FIRST_LAMP, SECOND_LAMP, MOVER]
        self.unused = list(NEW)

    def one_of(self, *values: Any) -> Any:
        return self.random.choice(values)

    def uuid(self) -> str:
        if self.random.random() < 0.03:
            return self.one_of("", "Lamp", "nonsense", NEW[-1], POST.upper())
        # The newest are often not there, because their spawn was refused or undone.
        return self.random.choice(self.uuids[:8])

    def new_uuid(self) -> dict:
        if not self.unused:
            return {}
        self.uuids.append(self.unused.pop(0))
        return {"Uuid": self.uuids[-1]}

    def number(self) -> float:
        return self.one_of(0, 1, -2, 0.5, 2.25, 10, -7.125)

    def place(self) -> list:
        return [self.number(), self.number(), self.number()]

    def components(self) -> dict:
        light = {"IntensityLm": self.one_of(100, 500, 3000, -1), "Color": [1, self.one_of(0.25, 0.5), 0]}
        choices = [
            {"Transform": {"Position": self.place()}},
            {"Transform": {"Scale": [1, self.one_of(1, 2, 3), 1]}},
            {"Transform": {"Rotation": self.one_of([0, 90, 0], [15, -30, 45], [0, 0, 0], [1, 0, 0, 0])}},
            {"PointLight": light},
            {"PointLight": self.one_of({}, {}, {}, None, {"NoSuchField": 1}, {"IntensityLm": "bright"})},
            {"ChildOf": {"Parent": self.uuid()}},
            {"ChildOf": {"Parent": self.one_of("Post", "Lamp", "Nobody")}},
            {"Tag": {"Tag": self.one_of("a", "b", "")}},
            {"Collider": {"Shape": self.one_of("Box", "Sphere", "Capsule", "Sphere", "Cone")}},
            {"RigidBody": {"MotionKind": self.one_of("Dynamic", "Static", "Kinematic", "Soft")}},
            {"Mesh": {"MeshAssetPath": "engine://primitives/" + self.one_of("box", "sphere", "cylinder", "none")}},
            {"NoSuchComponent": {}},
            {"Transfrom": {}},
        ]
        found: dict = {}
        for _ in range(self.one_of(1, 1, 2, 3)):
            found |= self.random.choices(choices, [9, 4, 3, 5, 2, 5, 1, 3, 2, 2, 3, 0.1, 0.1])[0]
        return found

    def edit(self) -> Request:
        name = self.one_of("Lamp", "Fence", "Post", "A b", "", "Box")
        spawn = {"Name": name, "Components": {"Transform": {}} | self.components()} | self.new_uuid()
        patch = {"Uuid": self.uuid()}
        for key, value in (
            ("Components", self.components()),
            ("Name", name),
            ("RemoveComponents", [self.one_of("PointLight", "Mesh", "ChildOf", "Transform", "Tag", "Nothing")]),
            ("LookAt", self.place()),
            ("KeepWorldTransform", True),
        ):
            if self.random.random() < (0.7 if key == "Components" else 0.12):
                patch[key] = value
        shape = {
            "Primitive": self.one_of(
                "engine://primitives/box", "engine://primitives/sphere", "engine://primitives/plane", "cat"
            ),
            "Name": name,
        } | self.new_uuid()
        prefab = {"Path": self.one_of(*[LAMP] * 9, "engine://prefabs/none.prefab.json"), "Position": self.place()}
        made = f"engine://prefabs/{self.one_of('made', 'other')}.prefab.json"
        return self.random.choices(
            [
                ("entity_spawn", spawn),
                ("entity_spawn", shape),
                ("entity_patch", patch),
                # Not the mover: two bodies in one place are pushed apart by the rules of the physics library.
                ("entity_duplicate", {"Uuid": self.one_of(*self.uuids[:3], *self.uuids[4:8])}),
                ("entity_despawn", {"Uuid": self.uuid()}),
                ("prefab_spawn", prefab | self.new_uuid()),
                ("prefab_create", {"Uuid": self.uuid(), "Path": made}),
                ("prefab_unpack", {"Uuid": self.uuid()}),
                ("prefab_create_variant", {"Base": LAMP, "Path": made}),
            ],
            [4, 2, 10, 2, 2, 2, 1, 1, 0.5],
        )[0]

    def request(self) -> Request:
        if self.random.random() < 0.6:
            return self.edit()
        return self.random.choices(
            [
                ("edit_undo", {}),
                ("edit_redo", {}),
                ("edit_history", {}),
                ("edit_revert", {"Step": self.random.randrange(1, 12)}),
                ("scene_changes", {}),
                (
                    "scene_save",
                    self.one_of({}, {}, {"Path": "engine://scenes/copy.scene.json"}, {"Uuids": [self.uuid()]}),
                ),
                ("scene_discard", {"Uuids": [self.uuid()]}),
                ("scene_reload", {}),
                ("scene_load", {"Path": self.one_of(YARD, "engine://scenes/copy.scene.json")}),
                ("sim_step", {"Frames": self.one_of(1, 3, 10)}),
                ("sim_set_paused", {"Paused": self.one_of(True, False)}),
                ("sim_stop", {}),
                ("world_query", self.query()),
                ("entity_inspect", {"Uuid": self.uuid()}),
                ("entity_local_to_world", {"Uuid": self.uuid(), "Points": [{"Position": self.place()}]}),
            ],
            [8, 4, 3, 2, 4, 3, 2, 1, 1, 3, 1, 1, 4, 2, 1],
        )[0]

    def query(self) -> dict:
        return self.one_of(
            {},
            {"Name": self.one_of("Lamp", "Post", "Nobody")},
            {"NameContains": self.one_of("am", "o", "x")},
            {"WithComponents": [self.one_of("PointLight", "Mesh", "Nothing")]},
            {"WithoutComponents": ["Mesh"], "ShowComponents": ["Transform"]},
            {"Uuid": self.uuid(), "ShowComponents": []},
            {"Tag": "a"},
            {"Limit": 2, "Offset": self.one_of(0, 1, 40)},
        )


def random_case(seed: int, length: int) -> list[Request]:
    editor = Random(seed)
    requests: list[Request] = [("scene_load", {"Path": YARD})]
    if seed % 3:
        requests.append(("sim_set_paused", {"Paused": True}))
    requests += [editor.request() for _ in range(length)]
    return [*requests, ("scene_changes", {}), ("edit_history", {}), ("world_query", {}), ("scene_save", {})]


def written_cases() -> dict[str, list[Request]]:
    load: Request = ("scene_load", {"Path": YARD})
    steps: Request = ("sim_step", {"Frames": 5, "Observe": {"Entities": ["Mover"], "EngineState": ["runtime"]}})
    keys = {"Frames": 4, "Inputs": [{"Keys": ["KeyW"], "Repeat": 2}, {"MoveAxis": [1, 0], "LookDelta": [3, 0]}]}
    copied = {"Entities": [{"Uuid": POST, "Name": "Pole", "Root": True, "Components": {"Transform": {}}}]}
    return {
        "loading": [
            load,
            ("scene_load", {"Path": "engine://scenes/none.scene.json"}),
            ("scene_load", {"Path": "engine://prefabs/lamp.prefab.json"}),
            ("scene_load", {}),
            ("scene_new", {}),
            ("scene_save", {}),
            ("scene_save", {"Path": "engine://scenes/new.scene.json"}),
            ("scene_save", {"Path": "nowhere/new.scene.json"}),
            ("scene_reload", {}),
            ("scene_recover", {}),
            ("world_query", {}),
        ],
        "playing": [
            load,
            steps,
            ("sim_step", keys),
            ("sim_step", {"Frames": 1, "Inputs": [{"Keys": ["Nonsense"]}]}),
            ("sim_step", {"Frames": 1, "Inputs": [{"Actions": ["Jump"], "Axes": {"MoveX": 1}}]}),
            ("sim_step", {}),
            ("sim_step", {"Frames": 1, "Observe": {"Entities": ["Nobody"]}}),
            ("sim_step", {"Frames": 1, "Observe": {"EngineState": ["nothing"], "Input": True}}),
            ("sim_step", {"Frames": 1, "Observe": {"Query": {"Name": "Mover"}}}),
            ("sim_set_speed", {"Speed": 0.5}),
            steps,
            ("sim_set_speed", {"Speed": 9}),
            ("sim_set_paused", {"Paused": True}),
            steps,
            ("sim_rewind", {"TimeSec": 0.05}),
            ("sim_rewind", {"TimeSec": 900}),
            steps,
            ("sim_stop", {}),
            ("sim_stop", {}),
            ("engine_state", {}),
            ("sequence_preview", {"Uuid": POST}),
        ],
        "replays": [
            load,
            ("replay_inspect", {}),
            steps,
            ("sim_step", keys),
            ("replay_inspect", {}),
            ("replay_save", {"Path": "save/play.replay.json"}),
            ("replay_save", {"Path": "somewhere.txt"}),
            ("replay_play", {"Path": "save/play.replay.json", "RunToEnd": True}),
            ("replay_inspect", {}),
            ("replay_play", {"Path": "save/none.replay.json"}),
            ("replay_stop", {}),
        ],
        "tunings": [
            load,
            ("world_query", {"IncludeResources": True, "Limit": 0}),
            ("tuning_patch", {"Domain": "camera", "Patch": {"NoSuchField": 1}}),
            ("tuning_patch", {"Domain": "nothing", "Patch": {}}),
            ("tuning_patch", {"Domain": "debug_draw", "Patch": {}}),
            ("tuning_save", {"Domain": "nothing"}),
            ("tuning_save", {"Domain": "debug_draw"}),
        ],
        "types and messages": [
            load,
            ("world_query", {"Schemas": ["Transform", "PointLight"], "Limit": 0}),
            ("world_query", {"Schemas": ["Nothing"]}),
            ("world_query", {"World": "ui"}),
            ("world_query", {"World": "moon"}),
            ("world_query", {"Wrold": "ui"}),
            ("world_send_request", {"Type": "Nothing", "Fields": {}}),
            ("world_send_request", {"Type": "SceneLoadRequest", "Fields": {"Scene": YARD}}),
            ("sim_step", {"Frames": 3}),
            ("world_read_messages", {"Type": "SceneReadyMessage"}),
            ("world_read_messages", {"Type": "Nothing"}),
            ("engine_state", {"Part": "nothing"}),
            ("engine_state", {"Part": "camera_rig"}),
            ("engine_state", {"Part": "input"}),
            ("no_such_tool", {}),
            ("entity_ptach", {}),
        ],
        "drawing and logs": [
            ("debug_draw", {"Line": {"Start": [0, 0, 0], "End": [1, 0, 0]}}),
            ("debug_draw", {"Box": {}, "Sphere": {}, "Axes": {}, "DurationFrames": 2}),
            ("debug_draw", {"Line": {"Start": [0, 0, 0]}}),
            ("debug_draw", {"DurationFrames": 0}),
            ("sim_step", {"Frames": 3}),
            ("debug_draw", {}),
            ("debug_draw", {"Clear": True}),
            ("log_read", {"Limit": 0}),
            ("log_read", {"MinLevel": "loud"}),
            ("log_read", {"Contains": "nothing has this text"}),
            ("log_set_level", {"Level": "debug", "Category": "Physics"}),
            ("log_set_level", {"Level": "debug", "Category": "Nothing"}),
            ("log_set_level", {}),
            ("engine_rebuild_restart", {}),
            ("navigation_bake", {}),
            ("engine_quit", {}),
        ],
        "copies": [
            load,
            ("entity_paste", {"Copied": copied}),
            ("entity_paste", {"Copied": {}}),
            ("entity_paste", {"Copied": {"Entities": [{"Name": "x"}]}}),
            ("entity_duplicate", {"Uuid": POST, "WithUuids": [FIRST_LAMP]}),
            ("edit_undo", {}),
            ("scene_changes", {}),
        ],
    }


def files_in(folder: Path) -> dict[str, str]:
    found = {}
    for file in sorted(folder.rglob("*")):
        if file.is_file() and file.name != "source_stamps.json":
            found[str(file.relative_to(folder))] = agent_content_cases.as_json_text(file)
    return found


def run(program: list[str], requests: list[Request], cpp: bool) -> tuple[list, dict[str, str]]:
    with tempfile.TemporaryDirectory() as temporary:
        folder = Path(temporary)
        for path, value in content().items():
            file = folder / "content" / path
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text(json.dumps(value))
        agent_content_cases.write_files(folder)
        named = [for_cpp(*request) if cpp else request for request in requests]
        batch = [
            {"jsonrpc": "2.0", "id": number, "method": name, "params": params}
            for number, (name, params) in enumerate(named)
        ]
        file = folder / "requests"
        file.write_text(json.dumps(batch).replace("<folder>", temporary))
        arguments = [str(folder / "content")]
        if cpp:
            folders = {"--content-root": "content", "--game-content-root": "game", "--save-dir": "save"}
            folders["--capture-dir"] = "capture"
            arguments = [text for option, name in folders.items() for text in (option, str(folder / name))]
            arguments.append("--rpc-file")
        command = [*program, *arguments, str(file)]
        environment = None if cpp else RUST_ENVIRONMENT
        ran = subprocess.run(command, capture_output=True, text=True, timeout=300, cwd=folder, env=environment)
        lines = [line for line in ran.stdout.splitlines() if line.startswith("[{")]
        if not lines:
            return [{"crashed": ran.returncode, "said": (ran.stderr or ran.stdout)[-1500:]}], {}
        written = lines[-1].replace(temporary, "<folder>")
        answers = [{key: value for key, value in one.items() if key != "jsonrpc"} for one in json.loads(written)]
        file.unlink()
        return answers, {path: text.replace(temporary, "<folder>") for path, text in files_in(folder).items()}


class Uuids:
    """Names the UUIDs that a program made itself by the order in which they come up."""

    def __init__(self) -> None:
        self.names: dict[str, str] = {uuid: uuid for uuid in (*OWN, LAMP_ROOT, BULB)}

    def replace(self, text: str) -> str:
        return UUID.sub(lambda found: self.names.setdefault(found[0], f"new uuid {len(self.names)}"), text)

    def replace_all(self, value: Any) -> Any:
        """Entities that are listed by UUID come in the order of their names, as chance orders those of new UUIDs."""
        named = json.loads(self.replace(json.dumps(value)))
        for holder in (named, named.get("result")) if isinstance(named, dict) else ():
            if isinstance(holder, dict) and isinstance(holder.get("Entities"), list):
                holder["Entities"].sort(key=lambda entity: self.place(entity.get("Uuid", "")))
        return named

    @staticmethod
    def place(uuid: str) -> tuple[int, str]:
        return (int(uuid.removeprefix("new uuid ")), "") if uuid.startswith("new uuid ") else (0, uuid)


def differences(cpp: Any, rust: Any, path: str = "") -> list[tuple[str, Any, Any]]:
    if isinstance(cpp, dict) and isinstance(rust, dict):
        found = []
        for key in sorted(cpp.keys() | rust.keys()):
            if key not in NOT_COMPARED:
                found += differences(cpp.get(key, "(nothing)"), rust.get(key, "(nothing)"), f"{path}.{key}")
        return found
    if isinstance(cpp, list) and isinstance(rust, list) and len(cpp) == len(rust):
        pairs = enumerate(zip(cpp, rust, strict=True))
        return [one for place, pair in pairs for one in differences(*pair, f"{path}[{place}]")]
    if isinstance(cpp, int | float) and isinstance(rust, int | float) and not isinstance(cpp, bool):
        if abs(cpp - rust) <= 1e-5 * max(1.0, abs(cpp)):
            return []
    if isinstance(cpp, str) and isinstance(rust, str) and cpp.lower() == rust.lower():
        return []
    if path.endswith(".Target") and cpp == "" and (UUID.fullmatch(rust) or rust.startswith("new uuid")):
        return []  # Rust shows the UUID of an entity that has no name.
    is_meant = any(re.search(meant, path) for meant in MEANT)
    return [] if cpp == rust or is_meant else [(path, cpp, rust)]


def as_lines(content: Any) -> list[str]:
    return json.dumps(content, indent=2).splitlines()


def compare(cpp_program: str, requests: list[Request]) -> list[tuple[str, str, Any, Any]]:
    cpp, cpp_files = run([cpp_program], requests, cpp=True)
    rust, rust_files = run([str(RUST)], requests, cpp=False)
    if "crashed" in cpp[0] or "crashed" in rust[0]:
        return [("no answer", " ", cpp[0], rust[0])]
    cpp_uuids, rust_uuids = Uuids(), Uuids()
    found = []
    for number in range(max(len(cpp), len(rust))):
        left, right = (
            uuids.replace_all(answers[number]) if number < len(answers) else {}
            for answers, uuids in ((cpp, cpp_uuids), (rust, rust_uuids))
        )
        request = requests[number]
        for path, one, other in differences(left, right):
            found.append((request[0], f"{number} {json.dumps(request[1])} {path}", one, other))
    for path in sorted(cpp_files.keys() | rust_files.keys()):
        left, right = (
            as_lines(uuids.replace_all(json.loads(files[path]))) if path in files else ["(no file)"]
            for files, uuids in ((cpp_files, cpp_uuids), (rust_files, rust_uuids))
        )
        changes = list(difflib.unified_diff(left, right, n=4, lineterm=""))
        if path.endswith(".replay.json"):
            # Rust has a newer format of recordings.
            changes = [line for line in changes if "StateHash" not in line and "SchemaVersion" not in line]
        if any(line[0] in "+-" and line[1:3] not in ("--", "++") for line in changes):
            found.append(("file", path, "", "\n".join(changes)))
    return found


def main() -> None:
    arguments = argparse.ArgumentParser(description=__doc__)
    arguments.add_argument("--cpp", required=True, help="plana of the C++ engine")
    arguments.add_argument("--random", type=int, default=40, help="how many random plays")
    arguments.add_argument("--first", type=int, default=0, help="the seed of the first one")
    arguments.add_argument("--length", type=int, default=40, help="requests in each")
    arguments.add_argument("--messages", action="store_true", help="compare the words of refusals, too")
    arguments.add_argument("--most", type=int, default=30, help="kinds of difference to show")
    options = arguments.parse_args()
    if not options.messages:
        MEANT[MESSAGE] = "words are for reading"
    if not shutil.which(options.cpp) or not RUST.exists():
        sys.exit("build plana of the C++ engine, and `cargo build -p plana_compare --example agent`")
    agent_content_cases.prepare()
    cases = written_cases() | agent_content_cases.written_cases()
    seeds = range(options.first, options.first + options.random)
    cases |= {f"random {seed}": random_case(seed, options.length) for seed in seeds}
    cases |= {f"content {seed}": agent_content_cases.random_case(seed, options.length // 3) for seed in seeds}
    kinds: collections.Counter = collections.Counter()
    examples = {}
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        for name, found in zip(cases, pool.map(lambda case: compare(options.cpp, case), cases.values()), strict=True):
            for command, path, cpp, rust in found:
                kind = (command, re.sub(r"\[\d+\]", "[]", path.rsplit(" ", 1)[-1]))
                kinds[kind] += 1
                examples.setdefault(kind, f"{name}: {path}\n    C++  {str(cpp)[:600]}\n    Rust {str(rust)[:600]}")
    print(f"{len(cases)} plays, {sum(map(len, cases.values()))} requests, {kinds.total()} differences")
    for kind, count in kinds.most_common(options.most):
        print(f"{count} x {kind[0]} {kind[1]}\n  {examples[kind]}")
    sys.exit(1 if kinds else 0)


if __name__ == "__main__":
    main()
