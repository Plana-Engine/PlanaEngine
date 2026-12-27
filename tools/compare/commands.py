"""Makes random commands and damaged content."""

import copy
import json
import random
from collections.abc import Callable
from typing import Any

from engines import Case, Engines

UUIDS = ["6ba7b810-9dad-41d1-80b4-00c04fd430c8", "6BA7B810-9DAD-41D1-80B4-00C04FD430C8"]
COMMON = (
    "Transform ChildOf Camera Projection Visibility DepthOfField Tag Mesh PointLight Collider RigidBody SkinnedMesh "
    "Animator SequencePlayer Prefab BoneSocket FollowLag CharacterController AnimationClipPlayer AnimationGraphPlayer"
).split()
BUILT_IN = ["Transform", "ChildOf", "Camera", "Projection", "Visibility", "DepthOfField"]
PATH_ENDINGS = {
    "a sound cue": ".soundcue.json",
    "a behavior": ".behavior.json",
    "a sequence": ".sequence.json",
    "an animation graph": ".animgraph.json",
    "a UI screen": ".ui.json",
}
# In a value, "@3" stands for the UUID of the third entity.
ODD_VALUES: list[Any] = [
    None, True, 0, -1, 1, 3.5, 1e39, -1e39, 1e308, -0.0, 2**31, 2**32, 2**63, 2**64 - 1, -(2**63), 5e-324,
    "", "x", "@1", "@2", "한글\u0000", "game://a.png", "engine://../x",
    [], {}, [1], [1, 2, 3], [0, 0, 0, 0], ["a"], {"a": 1}, [[1]], [None, 1, 2],
]  # fmt: skip


class Commands:
    def __init__(self, engines: Engines, game: str, seed: int):
        self.random = random.Random(seed)
        described = engines.types(game)
        self.types = {kind["name"]: kind for kind in described["types"]}
        self.elements = described["elements"]
        self.names = [name for name, kind in self.types.items() if not kind["runtime_only"] and name != "Name"]
        self.common = [name for name in COMMON if name in self.types]
        prefabs = {
            path: json.loads(file.read_text()) for path, file in engines.content_files(game, ".prefab.json").items()
        }
        self.prefabs = {path: prefab for path, prefab in prefabs.items() if len(json.dumps(prefab)) < 6000}
        self.prefab_paths = list(self.prefabs)
        scenes = [json.loads(file.read_text()) for file in engines.content_files(game, ".scene.json").values()]
        self.scenes = [scene for scene in scenes if len(json.dumps(scene)) < 60000]

    def entity(self) -> int:
        return self.random.randrange(12)

    def reference(self) -> str:
        return f"@{self.entity()}"

    def odd(self) -> Any:
        return copy.deepcopy(self.random.choice(ODD_VALUES))

    def number(self, field: dict) -> float:
        low = -10 if field["min"] is None else field["min"]
        high = max(10, low + 10) if field["max"] is None else field["max"]
        if self.random.random() < 0.07:
            return self.random.choice([low - 1, high + 1, 1e30])
        return round(self.random.uniform(low, high), self.random.choice([0, 1, 3]))

    def text(self, field: dict) -> str:
        refusal = field.get("refuses")
        if refusal and self.random.random() < 0.9:
            if "a prefab" in refusal:
                return self.random.choice(self.prefab_paths)
            ending = next((end for kind, end in PATH_ENDINGS.items() if kind in refusal), ".png")
            return self.random.choice(["", "game://a/b" + ending, "engine://c" + ending])
        return self.random.choice(["", "a", "walk", "한글 이름", "A/B", "a.b", "x" * 40])

    def scalar(self, kind: str, field: dict) -> Any:
        if kind in ("Float32", "Float64"):
            return self.number(field)
        if kind in ("Int32", "UInt32", "UInt64", "Int64"):
            return self.number(field) if self.random.random() < 0.05 else int(self.number(field))
        if kind == "Bool":
            return self.random.random() < 0.5
        if kind == "Enum":
            names = field["enum"] or field["schema"]["anyOf"][0]["enum"]
            return "Nope" if self.random.random() < 0.05 else self.random.choice(names)
        if kind in ("StringId", "String"):
            return self.text(field)
        if kind == "EntityRef":
            links = [self.reference(), self.reference(), self.reference()]
            return self.random.choice(["", "nobody", "00000000-0000-0000-0000-000000000000", UUIDS[0], *links])
        sizes = {"Vector2": 2, "Vector3": 3, "Vector4": 4, "WorldPosition64": 3, "Quaternion": 3}
        if size := sizes.get(kind):
            return [self.number(field) for _ in range(size + (self.random.random() < 0.03))]
        return self.odd()

    def value(self, field: dict) -> Any:
        if self.random.random() < 0.05:
            return self.odd()
        if field["kind"] == "Array":
            if element := field.get("element_type"):
                return [self.fields(self.elements[element]) for _ in range(self.random.randrange(4))]
            return [self.scalar(field["element_kind"], field) for _ in range(self.random.randrange(4))]
        if field["kind"] == "Object":
            keys = self.random.sample(["Camera", "Hero", "b", "c"], self.random.randrange(3))
            return {key: self.scalar(field["element_kind"], field) for key in keys}
        return self.scalar(field["kind"], field)

    def fields(self, kind: dict) -> dict:
        fields = kind["fields"]
        count = min(len(fields), self.random.choice([0, 1, 1, 2, 3, len(fields)]))
        values = {field["key"]: self.value(field) for field in self.random.sample(fields, count)}
        if self.random.random() < 0.02:
            values["NoSuch"] = 1
        return values

    def components(self) -> dict:
        found = {}
        for _ in range(self.random.choice([1, 1, 1, 2, 3, 4])):
            name = self.random.choice(self.common if self.random.random() < 0.75 else self.names)
            found[name] = self.fields(self.types[name])
        if self.random.random() < 0.03:
            found[self.random.choice(["Name", "Nope", "GlobalTransform", "CameraRuntime"])] = {}
        return found

    def damage(self, value: Any, times: int | None = None) -> Any:
        value = copy.deepcopy(value)
        for _ in range(times or self.random.choice([1, 1, 1, 2, 4])):
            spots: list[tuple[Any, Any]] = []
            waiting = [value]
            while waiting:
                holder = waiting.pop()
                keys = holder if isinstance(holder, dict) else range(len(holder)) if isinstance(holder, list) else ()
                for key in keys:
                    spots.append((holder, key))
                    waiting.append(holder[key])
            if not spots:
                return self.odd()
            # Often one of the few keys at the top, which the many deep ones would hide.
            holder, key = self.random.choice(spots if self.random.random() < 0.7 else spots[:40])
            other, other_key = self.random.choice(spots)
            way = self.random.random()
            if way < 0.35:
                holder[key] = self.odd()
            elif way < 0.55:
                del holder[key]
            elif way < 0.7:
                holder[key] = copy.deepcopy(other[other_key])
            elif isinstance(holder, dict):
                holder[other_key if isinstance(other_key, str) else "Extra"] = holder.pop(key)
            elif way < 0.8:
                holder.insert(key, copy.deepcopy(holder[key]))
            else:
                self.random.shuffle(holder)
        return value

    def command(self) -> dict:
        choose = self.random.choice
        entity = self.entity()
        prefab = choose(self.prefab_paths)

        def entities() -> list[int]:
            return [self.entity() for _ in range(choose([1, 1, 2, 3]))]

        def names() -> list[str]:
            return self.random.sample([*self.common, "Nope"], choose([1, 1, 2]))

        def options() -> dict:
            parent = {"parent": self.entity()} if self.random.random() < 0.4 else {}
            return parent | ({"scale": 2} if self.random.random() < 0.3 else {})

        def record_fields() -> dict:
            component = choose(self.common)
            keys = [field["key"] for field in self.types[component]["fields"]]
            picked = self.random.sample(keys, min(len(keys), choose([1, 2])))
            return {"op": "rec_fields", "e": entity, "component": component, "names": picked}

        names_to_number = ["A", "A 2", "B 9", "", "A 4294967295", "A 9" + "9" * 20]

        def moved() -> list[list[int]]:
            return [[self.entity(), self.entity()] for _ in range(choose([0, 1, 2]))]

        def insert() -> dict:
            kind = choose(BUILT_IN)
            return {"op": "cmd_insert", "e": entity, "type": kind, "value": self.fields(self.types[kind])}

        any_filter = choose(["All", "Saved", "Editable", "InFile"])
        writing_filter = choose(["All", "All", "Saved", "Editable"])
        weighted: list[tuple[float, Callable[[], dict]]] = [
            (8, lambda: {"op": "spawn", "name": choose(["A", "B", "A", "", "A 2", "한글"])}),
            (1, lambda: {"op": "spawn_uuid", "name": "U", "uuid": choose(["@1", "bad", "", *UUIDS])}),
            (3, lambda: {"op": "despawn", "e": entity}),
            (14, lambda: {"op": "patch", "e": entity, "components": self.components(), "filter": writing_filter}),
            (5, lambda: {"op": "patch", "e": entity, "components": {"ChildOf": {"Parent": self.reference()}}}),
            (2, lambda: {"op": "check", "e": entity, "components": self.components(), "filter": any_filter}),
            (4, lambda: {"op": "remove", "e": entity, "names": names()}),
            (1, lambda: {"op": "restore_engine", "e": entity, "components": self.components()}),
            (5, lambda: {"op": "sync"}),
            (0.3, lambda: {"op": "clear"}),
            (2, lambda: {"op": "cmd_despawn", "e": entity}),
            (4, insert),
            (2, lambda: {"op": "cmd_remove", "e": entity, "type": choose(BUILT_IN)}),
            (3, lambda: {"op": "cmd_spawn", "path": prefab, "x": 2, "name": choose(["", "P"]), **options()}),
            (2, lambda: {"op": "spawn_now", "path": prefab, "x": 3, "name": "", "root": choose("abcdef"), **options()}),
            (5, lambda: {"op": "apply"}),
            (1, lambda: {"op": "load_scene", "scene": choose(self.scenes)}),
            (1, lambda: {"op": "load_scene", "scene": self.damage(choose(self.scenes))}),
            (1, lambda: {"op": "hot_reload", "scene": self.damage(choose(self.scenes), 1)}),
            (0.5, lambda: {"op": "load_scene_with_edits", "scene": choose(self.scenes)}),
            (3, lambda: {"op": "scene"}),
            (4, lambda: {"op": "dump", "filter": any_filter}),
            (1, lambda: {"op": "inspect"}),
            (2, lambda: {"op": "snapshot", "slot": choose("ab")}),
            (2, lambda: {"op": "restore", "slot": choose("ab")}),
            (1, lambda: {"op": "prefab_reload", "path": prefab, "json": self.damage(self.prefabs[prefab])}),
            (0.5, lambda: {"op": "make_prefab_file", "path": prefab}),
            (1, lambda: {"op": "members", "e": entity}),
            (2, lambda: {"op": "descendants", "roots": entities()}),
            (1, lambda: {"op": "unique_name", "name": choose(names_to_number)}),
            (1, lambda: {"op": "check_parent", "e": entity, "parent": self.reference()}),
            (1, lambda: {"op": "rules"}),
            (1, lambda: {"op": "recheck"}),
            (1, lambda: {"op": "rule_errors", "e": entity, "components": self.components(), "names": names()}),
            (2, lambda: {"op": "build_prefab", "e": entity}),
            (3, lambda: {"op": "copy", "roots": entities()}),
            (3, lambda: {"op": "paste", "e": entity}),
            (2, lambda: {"op": "duplicate", "roots": entities()}),
            (1, lambda: {"op": "instance_of", "e": entity}),
            (1, lambda: {"op": "part_stays", "e": entity, "components": self.components(), "names": names()}),
            (1, lambda: {"op": "parts_can_go", "roots": entities()}),
            (1, lambda: {"op": "moved_links", "moved": moved()}),
            (2, lambda: {"op": "rec_spawn", "e": entity}),
            (4, record_fields),
            (1, lambda: {"op": "rec_name", "e": entity}),
            (1, lambda: {"op": "rec_removed", "e": entity, "component": choose(self.common)}),
            (1, lambda: {"op": "rec_destroyed", "e": entity}),
            (0.5, lambda: {"op": "edits_discard", "e": entity}),
            (1, lambda: {"op": "edits_forget", "e": entity, "scene": choose(self.scenes)}),
            (2, lambda: {"op": "edits"}),
            (1, lambda: {"op": "edits_inspect"}),
            (1, lambda: {"op": "edits_apply"}),
            (1, lambda: {"op": "edits_put", "scene": choose(self.scenes)}),
            (1, lambda: {"op": "take_instance"}),
            (1, lambda: {"op": "apply_instance"}),
            (1, lambda: {"op": "patch_backs"}),
            (1, lambda: {"op": "request", "type": choose(["SequencePlayRequest", "SoundPlayRequest", "Nope"]),
                         "fields": choose([{}, {"Cue": "game://a.soundcue.json"}, {"X": 1}, self.odd()])}),
            (1, lambda: {"op": "waiting"}),
            (1, lambda: {"op": "end_tick"}),
        ]  # fmt: skip
        make = self.random.choices([make for _, make in weighted], [weight for weight, _ in weighted])[0]
        return make()

    def some(self, count: int) -> Case:
        spawns = [{"op": "spawn", "name": name} for name in self.random.choice(["ABC", "A", "ABCDEF"])]
        return spawns + [self.command() for _ in range(count)]

    def case(self) -> Case:
        ends: Case = [{"op": "dump", "filter": "All"}, {"op": "scene"}, {"op": "inspect"}, {"op": "edits"}]
        return self.some(self.random.choice([10, 25, 60])) + ends
