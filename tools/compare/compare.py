"""Compares the Rust engine with the C++ one: see README.md."""

import argparse
import collections
import json
import re
import sys
from collections.abc import Callable
from pathlib import Path
from typing import Any

from commands import UUIDS, Commands
from engines import GAMES, ROOT, Case, Engines, Lines

NUMBER = re.compile(r"-?\d+(?:\.\d+)?(?:e[+-]?\d+)?")
PARSE_FAILURE = re.compile(r"(is not valid JSON|invalid JSON|line \d+, column \d+)")
# What the C++ program says on the left, the Rust one on the right.
MEANT = [
    ("the JSON parsers word their errors in their own way", PARSE_FAILURE, PARSE_FAILURE),
    (
        "C++ calls the outer object of recorded edits by another name",
        re.compile("scene_edits"),
        re.compile("SceneEdits"),
    ),
    (
        "C++ reads the layers of a terrain with code of its own, so it words their errors in its own way",
        re.compile("Terrain.Layers: element"),
        re.compile("TerrainLayer: "),
    ),
]
# Fields that only the code of their module, which is not ported, reads. When one refuses something, the entities of the
# two programs may differ from there on, so the rest of the case says nothing.
STAND_INS = ("WeatherPicker.Weathers", "LevelVariant.Scene")
NOT_GENERATED = ("InteractableRuntime.fields.Slots.replicated",)
MEANT_IN_TYPES = (
    # The C++ texts name Jolt, or what it does.
    "RigidBody.description",
    "RigidBody.fields.ContinuousCollisionDetection.description",
    "RigidBody.fields.ContinuousCollisionDetection.schema.description",
    "CharacterController.description",
    "Ragdoll.description",
    # C++ does not tell the type of these elements.
    "Terrain.fields.Layers.element_type",
    "Terrain.fields.Layers.schema.items",
    # State between ticks that the Rust code keeps in another form.
    "AnimatorRuntime.fields.StateMovingClip",
    "SpringBoneRuntime.fields",
    "SpringBoneRuntime.description",
    "WeatherRuntime.fields.Following.schema.description",
    # C++ prints the number of 32 bits with all its digits.
    "NavigationAgent.fields.ArriveDistanceM.min",
    "NavigationAgent.fields.ArriveDistanceM.schema.minimum",
)


def same_text(text: str) -> str:
    """`text` without what the comparison does not judge."""
    # What the Rust compiler refuses, the C++ asserts at run time.
    text = text.split(" ASSERT Commands::")[0]
    # The generated components have no angle type.
    text = text.replace(" angle number", " float32 number")
    # State between ticks that the Rust code keeps in another form.
    text = re.sub(r'"StateMovingClip":-?\d+,', "", text)
    text = re.sub(r'"SpringBoneRuntime":\{[^{}]*\}', '"SpringBoneRuntime":{}', text)
    # The two engines hold other objects of their own.
    text = re.sub(r'"ResourceCount":\d+,|"Subsystem":"[^"]*",', "", text)
    text = re.sub(r"\(known: ([^)]*)\)", lambda known: " ".join(sorted(known[1].split(", "))), text)
    return NUMBER.sub(lambda number: repr(float(number[0]) or 0.0), text)


class Report:
    def __init__(self) -> None:
        self.results = 0
        self.kinds: collections.Counter = collections.Counter()
        self.meant: collections.Counter = collections.Counter()
        self.examples: dict = {}

    def is_same(self, cpp: str, rust: str) -> bool:
        if cpp == rust or same_text(cpp) == same_text(rust):
            return True
        for reason, in_cpp, in_rust in MEANT:
            if in_cpp.search(cpp) and in_rust.search(rust):
                self.meant[reason] += 1
                return True
        return False

    def first_difference(self, cpp: list[str], rust: list[str]) -> tuple[int, str, str] | None:
        for place in range(max(len(cpp), len(rust))):
            left = cpp[place] if place < len(cpp) else "nothing"
            right = rust[place] if place < len(rust) else "nothing"
            self.results += 1
            if not self.is_same(left, right):
                if any(f"{field}: " in line for field in STAND_INS for line in (left, right)):
                    self.meant["a field that is only a stand-in"] += 1
                    return None
                return place, left, right
        return None

    def add(self, game: str, cases: list[Case], cpp: Lines, rust: Lines, names: list[str] | None = None) -> None:
        for number, case in enumerate(cases):
            found = self.first_difference(cpp.get(number, []), rust.get(number, []))
            if found is None:
                continue
            place, left, right = found
            command = case[place] if place < len(case) else {"op": "?"}
            left, right = around_difference(left, right)
            kind = (command["op"], re.sub(r"[0-9a-f-]{8,}|\d+|'[^']*'", "#", f"{left[60:110]} <> {right[60:110]}"))
            self.kinds[kind] += 1
            name = names[number] if names else f"case {number}"
            self.examples.setdefault(kind, f"{game}, {name}, line {place}\n  C++  {left}\n  Rust {right}")

    def show(self, most: int) -> bool:
        print(f"{self.results} results, {self.kinds.total()} cases with a difference")
        for reason, count in self.meant.items():
            print(f"  meant, {count} times: {reason}")
        for kind, count in self.kinds.most_common(most):
            print(f"{count} x {kind[0]}: {self.examples[kind]}")
        return not self.kinds


def around_difference(left: str, right: str) -> tuple[str, str]:
    shared = min(len(left), len(right))
    place = next((place for place in range(shared) if left[place] != right[place]), shared)
    return left[max(0, place - 60) : place + 240], right[max(0, place - 60) : place + 240]


def compare_types(engines: Engines, module: str, report: Report) -> None:
    def walk(cpp: Any, rust: Any, path: str) -> None:
        report.results += 1
        if any(name in path for name in NOT_GENERATED + MEANT_IN_TYPES):
            return
        if isinstance(cpp, dict) and isinstance(rust, dict):
            for key in cpp.keys() | rust.keys():
                walk(cpp.get(key, "nothing"), rust.get(key, "nothing"), f"{path}.{key}")
        elif isinstance(cpp, list) and isinstance(rust, list) and len(cpp) == len(rust):
            for place, (left, right) in enumerate(zip(cpp, rust, strict=True)):
                name = left.get("name") or left.get("key") if isinstance(left, dict) else None
                walk(left, right, f"{path}.{name or place}")
        elif cpp != rust and not (path.endswith("description") and cpp in ("", "nothing")):
            report.kinds[(path, "")] += 1
            report.examples[(path, "")] = f"\n  C++  {str(cpp)[:300]}\n  Rust {str(rust)[:300]}"

    # What only the C++ program tells, for generate_components.py.
    for_generator = {"followers", "made", "refuses", "element_default", "moves_entity"}

    def plain(value: Any) -> Any:
        if isinstance(value, dict):
            return {key: plain(member) for key, member in value.items() if key not in for_generator}
        if isinstance(value, list) and value and isinstance(value[0], dict):
            # By key: the generated components have the fields of a struct inside them together.
            found = [plain(element) for element in value]
            return {field["key"]: field for field in found} if value and "key" in value[0] else found
        return value

    cpp, rust = engines.types(module), engines.rust_types(module)
    for part in ("types", "elements", "requests", "tunings"):
        left, right = plain(cpp[part]), plain(rust[part])
        if isinstance(left, list):
            left, right = ({kind["name"]: kind for kind in kinds} for kinds in (left, right))
        if module != "world" and part != "types":
            # Of a module that is not ported only the components are generated, and the C++ program registers no more.
            both = left.keys() & right.keys()
            left, right = ({name: kinds[name] for name in both} for kinds in (left, right))
        walk(left, right, part)


def content_cases(engines: Engines, commands: Commands, game: str) -> dict[str, Case]:
    cases: dict[str, Case] = {}
    for path, file in engines.content_files(game, ".scene.json").items():
        scene = json.loads(file.read_text())
        cases[path] = [
            {"op": "load_scene_file", "path": path},
            *({"op": "dump", "filter": name} for name in ("All", "Saved", "Editable", "InFile")),
            *({"op": op} for op in ("inspect", "scene", "sync", "dump", "rules", "recheck")),
            {"op": "snapshot", "slot": "a"},
            *({"op": op, "scene": scene} for op in ("file_form", "resolve_names", "hot_reload")),
            *({"op": op} for op in ("scene", "clear", "dump")),
            {"op": "restore", "slot": "a"},
            {"op": "dump"},
            {"op": "load_scene", "scene": scene},
            {"op": "dump"},
        ]
    for path, file in engines.content_files(game, ".prefab.json").items():
        prefab = json.loads(file.read_text())
        cases[path] = [
            {"op": "read_prefab", "path": path},
            {"op": "make_prefab_file", "path": path},
            {"op": "check_variants", "path": path, "json": prefab},
            {"op": "cmd_spawn", "path": path, "name": "A", "x": 2.5},
            {"op": "cmd_spawn", "path": path, "name": "", "x": -1, "scale": 2},
            *({"op": op} for op in ("apply", "dump", "scene")),
            {"op": "spawn_now", "path": path, "name": "S", "x": 3, "root": "r"},
            {"op": "members", "e": 0},
            {"op": "members", "e": 1},
            {"op": "instance_of", "e": 2},
            *({"op": op} for op in ("rules", "dump", "scene")),
            {"op": "prefab_reload", "path": path, "json": prefab},
            {"op": "build_prefab", "e": 0},
            {"op": "copy", "roots": [0, 1]},
            {"op": "paste", "e": 0},
            {"op": "duplicate", "roots": [0]},
            *({"op": op} for op in ("scene", "dump")),
        ]
    return cases


def damaged_cases(engines: Engines, commands: Commands, game: str, count: int, name: str) -> list[Case]:
    choose = commands.random.choice
    ends: Case = [{"op": "dump", "filter": "All"}, {"op": "scene"}]
    cases: list[Case] = []
    # Their edits are saved, damaged and read again, so the C++ program has to say first what they are.
    edited: list[Case] = []
    for number in range(count):
        kind = commands.random.random()
        if kind < 0.4:
            scene = commands.damage(choose(commands.scenes))
            cases.append(
                [
                    {"op": "load_scene", "scene": scene},
                    {"op": "sync"},
                    *ends,
                    {"op": "snapshot", "slot": "a"},
                    {"op": "hot_reload", "scene": commands.damage(scene, 1)},
                    *ends,
                    {"op": "restore", "slot": "a"},
                    {"op": "file_form", "scene": scene},
                    {"op": "resolve_names", "scene": scene},
                ]
            )
        elif kind < 0.75:
            original = choose(commands.prefab_paths)
            prefab = commands.damage(commands.prefabs[original])
            path = f"game://prefabs/zz_{number}.prefab.json"
            cases.append(
                [
                    {"op": "write_file", "path": path, "json": prefab},
                    {"op": "read_prefab", "path": path},
                    {"op": "make_prefab_file", "path": path},
                    {"op": "cmd_spawn", "path": path, "x": 1, "name": "P"},
                    {"op": "spawn_now", "path": path, "x": 1, "name": "P", "root": "k"},
                    *ends,
                    {"op": "prefab_reload", "path": path, "json": commands.damage(prefab, 1)},
                    *ends,
                    {"op": "check_variants", "path": original, "json": prefab},
                    {"op": "rules"},
                    {"op": "instance_of", "e": 1},
                    {"op": "members", "e": 0},
                    *ends,
                ]
            )
        elif kind < 0.88:
            edited.append([*commands.some(20), {"op": "rec_spawn", "e": commands.entity()}, {"op": "edits"}])
        else:
            entries = [
                {"Uuid": choose([*UUIDS, "@1"]), "Name": "x", "Root": True, "Components": commands.components()}
                for _ in range(choose([1, 2, 3]))
            ]
            copied = {"Entities": entries}
            if commands.random.random() < 0.6:
                copied = commands.damage(copied)
            cases.append([*commands.some(8), {"op": "set_clip", "clip": copied}, {"op": "paste", "e": 1}, *ends])
    recorded = engines.run_cpp(edited, game, name)
    for number, case in enumerate(edited):
        lines = recorded.get(number, [])
        if len(lines) != len(case) or not json.loads(lines[-1])["Entities"]:
            continue
        entity = commands.entity()
        cases.append(
            [
                *case,
                {"op": "edits_from", "json": commands.damage(json.loads(lines[-1]))},
                *({"op": op} for op in ("edits_inspect", "edits_apply", "edits")),
                {"op": "rec_fields", "e": entity, "component": "Transform", "names": ["Position", "Nope"]},
                {"op": "rec_name", "e": entity},
                {"op": "rec_destroyed", "e": entity},
                {"op": "edits_apply"},
                {"op": "edits_put", "scene": commands.damage(choose(commands.scenes), 1)},
                *({"op": op} for op in ("take_instance", "apply_instance", "patch_backs", "edits", "dump")),
            ]
        )
    return cases


def broken_bytes_cases(engines: Engines, commands: Commands, game: str, count: int) -> list[Case]:
    choose, chance = commands.random.choice, commands.random
    pieces = [b'"', b"{", b"}", b"[", b"]", b",", b":", b"\\", b"\\ud800", b"\\u0000", b"1e999", b"-", b"NaN"]
    pieces += [b"\xff\xfe", b"\xef\xbb\xbf", b"//x\n", b"\x00", b"0", b"9" * 22, b"null", b"\t"]
    files = engines.content_files(game, ".prefab.json") | engines.content_files(game, ".scene.json")
    contents = [(path, file.read_bytes()) for path, file in files.items() if file.stat().st_size < 40000]
    engines.extra = []
    cases = []
    for number in range(count):
        original, text = choose(contents)
        content = bytearray(text)
        for _ in range(choose([1, 1, 2, 5])):
            place, way = chance.randrange(len(content)), chance.random()
            if way < 0.3:
                content[place] = chance.randrange(256)
            elif way < 0.5:
                del content[place : place + choose([1, 1, 4, 50])]
            elif way < 0.7:
                content[place:place] = choose(pieces)
            elif way < 0.8:
                del content[place:]
            else:
                start = chance.randrange(len(content))
                content[place:place] = content[start : start + choose([5, 40, 300])]
            content = content or bytearray(b" ")
        is_scene = original.endswith(".scene.json")
        path = f"scenes/broken_{number}.scene.json" if is_scene else f"prefabs/broken_{number}.prefab.json"
        engines.extra.append((path, bytes(content)))
        ops = ["load_scene_file"] if is_scene else ["read_prefab", "make_prefab_file", "cmd_spawn"]
        ends: Case = [{"op": "apply"}, {"op": "dump", "filter": "All"}, {"op": "scene"}]
        cases.append([*({"op": op, "path": f"game://{path}"} for op in ops), *ends])
    return cases


def shrink(engines: Engines, game: str, case: Case) -> None:
    """Prints the fewest commands of `case` whose results still differ."""
    report = Report()

    def difference(case: Case) -> tuple[int, str, str] | None:
        cpp, rust = engines.run([case], game, "shrink")
        return report.first_difference(cpp.get(0, []), rust.get(0, []))

    found = difference(case)
    if found is None:
        sys.exit("this case shows no difference")
    case = case[: found[0] + 1]
    place = 0
    while place < len(case) - 1:
        shorter = case[:place] + case[place + 1 :]
        if difference(shorter):
            case = shorter
        else:
            place += 1
    for command in case:
        print(json.dumps(command, ensure_ascii=False)[:2000])
    if found := difference(case):
        left, right = around_difference(found[1], found[2])
        print("C++ ", left, "\nRust", right)


def main() -> None:
    arguments = argparse.ArgumentParser(description=__doc__)
    arguments.add_argument("--cpp", type=Path, required=True, help="the checkout that build_cpp.py used")
    arguments.add_argument("--out", type=Path, default=ROOT / "scratch/compare")
    arguments.add_argument("--games", nargs="*", default=GAMES)
    arguments.add_argument("--seed", type=int, default=1)
    arguments.add_argument("--count", type=int, default=200, help="cases for each game")
    arguments.add_argument("--show", type=int, default=10, help="how many kinds of difference to print")
    arguments.add_argument("what", choices=["types", "content", "random", "damaged", "bytes", "shrink"])
    arguments.add_argument("shrink", nargs="*", help="shrink <what> <game> <seed> <count> <case>")
    options = arguments.parse_args()
    engines = Engines(options.cpp, options.out)

    def make(what: str, game: str, seed: int, count: int) -> tuple[list[Case], list[str] | None]:
        commands = Commands(engines, game, seed)
        makers: dict[str, Callable[[], list[Case]]] = {
            "random": lambda: [commands.case() for _ in range(count)],
            "damaged": lambda: damaged_cases(engines, commands, game, count, f"damaged{seed}"),
            "bytes": lambda: broken_bytes_cases(engines, commands, game, count),
        }
        if what == "content":
            named = content_cases(engines, commands, game)
            return list(named.values()), list(named)
        return makers[what](), None

    if options.what == "shrink":
        what, game, seed, count, number = options.shrink
        shrink(engines, game, make(what, game, int(seed), int(count))[0][int(number)])
        return
    report = Report()
    if options.what == "types":
        for module in ["world", *options.games]:
            compare_types(engines, module, report)
    for game in options.games if options.what != "types" else ():
        cases, names = make(options.what, game, options.seed, options.count)
        cpp, rust = engines.run(cases, game, f"{options.what}{options.seed}")
        report.add(game, cases, cpp, rust, names)
    sys.exit(0 if report.show(options.show) else 1)


if __name__ == "__main__":
    main()
