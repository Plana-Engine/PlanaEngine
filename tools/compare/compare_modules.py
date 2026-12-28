"""Compares single modules, which need no scenes and games, with the C++ ones: see README.md."""

import argparse
import copy
import json
import random
import subprocess
import sys
from collections.abc import Iterator
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Any

from compare import MEANT
from engines import ROOT, RUST

CRATE = {
    "SchemaVersion": 5,
    "Entities": [
        {
            "Uuid": "11111111-1111-4111-8111-111111111111",
            "Name": "Crate",
            "Components": {"Transform": {}, "Life": {"Points": 50.0}, "Replicated": {}},
        },
        {
            "Uuid": "22222222-2222-4222-8222-222222222222",
            "Name": "Lid",
            "Components": {
                "Transform": {},
                "ChildOf": {"Parent": "11111111-1111-4111-8111-111111111111"},
                "Replicated": {},
            },
        },
    ],
}
VALUES = [None, True, 0, 1, -1, 0.5, 2.5, 1e9, 70000, "", "Sprite", "Mesh", [], {}, [0.1, 0.4], [1, 1, 1, 1]]
VALUES += [{"Random": [0.2, 0.7]}, {"Random": [2, 1]}, {"OverLife": [[0, 1], [0.6, 0]]}, {"OverLife": []}, "Lit"]
VALUES += [{"Gradient": [[0, [1, 1, 1, 1]], [1, [1, 0, 0, 0]]]}, "engine://t", "Distortion", "Effect", "Drag"]


def is_meant(path: str, cpp: Any, rust: Any) -> bool:
    """Where the two differ on purpose."""
    if path.endswith(".bytes"):
        # C++ also sends an empty owner for what is never handed over: the game resources and what a guest steers.
        # The fields of a component added later come last there and in the order of the types here.
        return abs(cpp - rust) <= 10 + cpp * 0.03
    if path.endswith((".Init", ".Update")):
        # An empty list of modules is left out, so that the answer can be sent back as a patch.
        return cpp == [] and rust == "nothing"
    if path.endswith(".EntityUuid"):
        # The instance of an entity without an effect does not know its entity in C++.
        return cpp == "00000000-0000-0000-0000-000000000000"
    # A section of an effect has its title in Rust also when it is the only one of its kind.
    return path.endswith(".title") and path.count(".") == 2 and cpp == ""


def places(value: Any, found: list) -> list:
    """Every (container, key) in `value`."""
    keys = value.keys() if isinstance(value, dict) else range(len(value)) if isinstance(value, list) else ()
    for key in list(keys):
        found.append((value, key))
        places(value[key], found)
    return found


def damage(chance: random.Random, value: Any, times: int) -> Any:
    value = copy.deepcopy(value)
    for _ in range(times):
        container, key = chance.choice(places(value, []))
        way = chance.random()
        if way < 0.25:
            del container[key]
        elif way < 0.6:
            container[key] = copy.deepcopy(chance.choice(VALUES))
        elif way < 0.7 and isinstance(container, list):
            container.append(copy.deepcopy(container[key]))
        elif way < 0.8 and isinstance(container, dict):
            container[str(key) + chance.choice(["x", ""])] = 1
        else:
            other, place = chance.choice(places(value, []))
            container[key] = copy.deepcopy(other[place])
        if not value:
            break
    return value


def random_patch(chance: random.Random, effect: dict, schema: dict) -> dict:
    emitters: dict = {}
    names = [emitter["Name"] for emitter in effect["Emitters"]]
    for _ in range(chance.choice([1, 1, 2, 3])):
        name = chance.choice([*names, "new", "new"])
        change: Any = {}
        for _ in range(chance.choice([1, 2, 4])):
            what = chance.choice(["Init", "Update", "Render", "Options", "Spawn", "Copy", "Emitter", "Gone"])
            if what in ("Init", "Update"):
                module = chance.choice(list(schema[what]))
                starts = schema[what][module]["StartsWith"]
                change.setdefault(what, {})[module] = chance.choice([{}, None, starts, {}])
            elif what == "Render":
                change.setdefault("Render", {})["Type"] = chance.choice(list(schema["Render"]))
            elif what == "Options":
                option = chance.choice(list(schema["RenderOptions"]))
                change.setdefault("Render", {})[option] = chance.choice([{}, None])
            elif what == "Spawn":
                change["Spawn"] = {"RatePerSec": chance.choice([5, None]), "BurstCount": 3}
            elif what == "Copy":
                change["CopyOf"] = chance.choice([*names, "nobody"])
            elif what == "Emitter":
                change["MaxParticles"] = chance.choice([10, 5000, None])
        emitters[name] = None if chance.random() < 0.1 else change
    patch = {"Emitters": emitters, **({"MaxInstances": chance.choice([2, None])} if chance.random() < 0.2 else {})}
    return damage(chance, patch, 1) if chance.random() < 0.2 else patch


def random_play(chance: random.Random, effects: list[dict]) -> dict:
    paths = ["a", "b", "c"]
    playbacks = ["Continuous", "Once", "Repeat"]

    def op() -> list:
        kind = chance.choice(
            ["add", "add", "load", "edit", "drop", "counts", "clear", "remove", "emitting", "burst", "burst", "path"]
            + ["playback"]
        )
        at = chance.randrange(9)
        effect = copy.deepcopy(chance.choice(effects))
        if chance.random() < 0.5:
            effect["MaxInstances"] = 1
        return {
            "add": ["add", chance.choice([*paths, "missing", ""]), chance.choice(playbacks), chance.uniform(-9, 9)],
            "load": ["load", chance.choice(paths), effect],
            "edit": ["edit", chance.choice(paths), effect],
            "emitting": ["emitting", at, chance.random() < 0.7],
            "burst": ["burst", at, chance.choice([1, 2, 7])],
            "path": ["path", at, chance.choice(paths)],
            "playback": ["playback", at, chance.choice(playbacks)],
        }.get(kind, [kind, at])

    first = [["load", path, chance.choice(effects)] for path in paths] + [["add", "a", "Once", 1.0]]
    steps, frame = [{"ops": first, "delta": 1 / 60, "frame": 1}], 1
    for _ in range(300):
        frame += chance.random() < 0.8
        delta = chance.choice([1 / 60] * 12 + [0.0, 0.25, 3.0])
        steps.append({"ops": [op() for _ in range(chance.random() < 0.15)], "delta": delta, "frame": frame})
    return {"op": "play", "steps": steps}


def random_net(chance: random.Random) -> dict:
    is_bad = chance.random() < 0.7
    line = {
        "latency": chance.choice([0.0, 0.03, 0.08]),
        "jitter": chance.choice([0.02, 0.05]) if is_bad else 0.0,
        "loss": chance.choice([0.05, 0.15]) if is_bad else 0.0,
        "duplicates": 0.05 if is_bad else 0.0,
        "seed": chance.randrange(1 << 40),
    }
    entities = chance.choice([4, 12, 60])

    def op() -> list:
        kind = chance.choice(
            ["move"] * 12
            + ["points", "points", "fatigue", "fatigue", "mood", "only_here", "give", "give", "despawn"]
            + ["burn", "stop_burning", "no_life", "wave", "spawn", "crate"]
        )
        at, rate = chance.randrange(1000), chance.choice([0, 12.5, 40, 99.25])
        return {
            "move": [kind, at, chance.uniform(-50, 50), chance.uniform(0, 5), chance.uniform(-900, 900)],
            "points": [kind, at, rate],
            "fatigue": [kind, at, rate],
            "mood": [kind, at, chance.choice(["calm", "angry", "", "아주 화남"])],
            "only_here": [kind, at, 7],
            "give": [kind, at, chance.randrange(4)],
            "burn": [kind, at, chance.randrange(1000)],
            "wave": [kind, chance.randrange(9)],
            "spawn": [kind, chance.randrange(12)],
        }.get(kind, [kind, at])

    ticks: list[list] = [[] for _ in range(420)]
    ticks[2].append(["join", 1])
    ticks[chance.choice([3, 150])].append(["join", 2])
    for tick in ticks[5:]:
        for _ in range(chance.choice([0, 0, 1, 2])):
            tick.append(["do", chance.choice([0, 0, 0, 1, 2]), op()])
    if chance.random() < 0.4:
        ticks[250].append(["do", 0, ["load", chance.choice(["cave", "town"])]])
    if chance.random() < 0.3:
        ticks[200].append(["do", chance.choice([1, 2]), [chance.choice(["close", "crash"])]])
        ticks[260].append(["join", 1])
    return {"op": "net", "line": line, "entities": entities, "ticks": ticks}


def run(program: list, folder: Path, commands: list[dict], name: str) -> list[str]:
    given, out = folder / f"{name}.in", folder / f"{name}.out"
    given.write_text("".join(json.dumps(command) + "\n" for command in commands))
    result = subprocess.run([*program, folder / "game", given, out], capture_output=True, text=True)
    lines = out.read_text(errors="replace").splitlines()
    if result.returncode != 0:
        lines.append(f'"ended with {result.returncode}"')
    return lines


def differences(cpp: Any, rust: Any, path: str) -> Iterator[tuple[str, Any, Any]]:
    if isinstance(cpp, dict) and isinstance(rust, dict):
        for key in sorted(cpp.keys() | rust.keys()):
            yield from differences(cpp.get(key, "nothing"), rust.get(key, "nothing"), f"{path}.{key}")
    elif isinstance(cpp, list) and isinstance(rust, list) and len(cpp) == len(rust):
        for place, (left, right) in enumerate(zip(cpp, rust, strict=True)):
            yield from differences(left, right, f"{path}[{place}]")
    elif cpp != rust or isinstance(cpp, bool) != isinstance(rust, bool):
        if is_meant(path, cpp, rust):
            return
        both = isinstance(cpp, str) and isinstance(rust, str)
        if not (both and any(left.search(cpp) and right.search(rust) for _, left, right in MEANT)):
            yield path, cpp, rust


def main() -> None:
    arguments = argparse.ArgumentParser(description=__doc__)
    arguments.add_argument("--out", type=Path, default=ROOT / "scratch/compare")
    arguments.add_argument("--seed", type=int, default=1)
    arguments.add_argument("--count", type=int, default=200)
    arguments.add_argument("--show", type=int, default=10)
    arguments.add_argument("what", choices=["net", "particles"])
    options = arguments.parse_args()
    chance = random.Random(options.seed)
    folder = options.out.resolve()
    (folder / "game/prefabs").mkdir(parents=True, exist_ok=True)
    (folder / "game/prefabs/crate.prefab.json").write_text(json.dumps(CRATE))
    programs = {"cpp": [folder / "modules"], "rust": [RUST, "modules"]}

    if options.what == "net":
        commands = [random_net(chance) for _ in range(options.count)]
    else:
        files = [*ROOT.glob("engine/content/**/*.particle.json"), *ROOT.glob("games/**/*.particle.json")]
        effects = [json.loads(file.read_text()) for file in sorted(files)]
        schema = json.loads(run(programs["cpp"], folder, [{"op": "schema"}], "schema")[0])
        commands = [{"op": "schema"}]
        for effect in effects:
            commands += [{"op": "parse", "effect": effect}, {"op": "keyed", "effect": effect}]
        for _ in range(options.count):
            effect = chance.choice(effects)
            commands.append({"op": "parse", "effect": damage(chance, effect, chance.choice([1, 1, 2, 4]))})
            commands.append({"op": "patch", "effect": effect, "patch": random_patch(chance, effect, schema)})
            changed = [effect]
            for _ in range(2):
                patch = {"op": "patch", "effect": changed[-1], "patch": random_patch(chance, effect, schema)}
                result = json.loads(run(programs["cpp"], folder, [patch], "patch")[0])
                changed.append(result if "Emitters" in result else changed[-1])
                commands.append({"op": "parse", "effect": changed[-1]})
            commands.append({"op": "revert", "before": changed[0], "after": changed[1], "now": changed[2]})
        commands += [random_play(chance, effects) for _ in range(options.count // 10)]

    size = max(1, -(-len(commands) // 2))
    found: dict[str, list[str]] = {}
    with ThreadPoolExecutor(4) as pool:
        running = {
            (name, first): pool.submit(run, program, folder, commands[first : first + size], f"{name}{first}")
            for first in range(0, len(commands), size)
            for name, program in programs.items()
        }
        for (name, _), lines in running.items():
            found.setdefault(name, []).extend(lines.result())
    different = 0
    for number, (command, cpp, rust) in enumerate(zip(commands, found["cpp"], found["rust"], strict=False)):
        if first := next(differences(json.loads(cpp), json.loads(rust), ""), None):
            different += 1
            if different <= options.show:
                print(
                    f"{number} {command['op']} {first[0]}\n  C++  {str(first[1])[:300]}\n  Rust {str(first[2])[:300]}"
                )
    results = {name: len(lines) for name, lines in found.items()}
    print(f"{len(commands)} commands, {results} results, {different} differ")
    sys.exit(0 if different == 0 and set(results.values()) == {len(commands)} else 1)


if __name__ == "__main__":
    main()
