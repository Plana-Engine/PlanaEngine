"""Writes src/game_components.rs: the components of the modules that are not ported, from what the C++ program says."""

import argparse
import json
import re
import subprocess
from pathlib import Path
from typing import Any

from engines import GAMES, ROOT, Engines

HEADER = """\
//! Components of the engine modules that are not ported and of the games, written by `generate_components.py` from
//! what the C++ engine says of them.
#![allow(clippy::all, clippy::pedantic, dead_code, unused_imports)]
use std::collections::BTreeMap;

use plana_anim::components::*;
use plana_core::json::Json;
use plana_core::math::*;
use plana_core::reflect::{FieldFilter, FieldValue};
use plana_core::string_id::StringId;
use plana_world::weather::Weather;
use plana_world::components::*;
use plana_world::entity::EntityRef;
use plana_world::world::World;
use plana_world::{Component, Reflect};

fn read<T: FieldValue>(text: &str) -> T {
    T::from_json(&Json::parse(text.as_bytes()).unwrap(), FieldFilter::All).unwrap()
}
"""
RUST_TYPES = {
    "Bool": "bool", "Float32": "f32", "Float64": "f64", "UInt32": "u32", "Int32": "i32", "UInt64": "u64",
    "Int64": "i64", "Vector2": "Vec2", "Vector3": "Vec3", "Vector4": "Vec4", "Quaternion": "Quat",
    "WorldPosition64": "WorldPosition", "EntityRef": "EntityRef", "StringId": "StringId", "String": "String",
    # Its members are known only to the C++ code.
    "Object": "Json",
}  # fmt: skip
FLAGS = {4: "required", 8: "linear_color", 16: "advanced", 32: "view_option"}


def literal(text: str) -> str:
    return json.dumps(text, ensure_ascii=False)


def snake_case(name: str) -> str:
    name = re.sub(r"([a-z0-9])([A-Z])", r"\1_\2", name)
    return re.sub(r"([A-Z]+)([A-Z][a-z])", r"\1_\2", name).lower()


def is_zero(value: Any) -> bool:
    if isinstance(value, list):
        return all(isinstance(element, (int, float)) and element == 0 for element in value)
    return value in ({}, "", 0, False)


class Writer:
    def __init__(self, engines: Engines):
        described = {game: engines.types(game) for game in GAMES}
        self.ported = {kind["name"] for kind in engines.rust_types("ported")["types"]}
        self.types: dict[str, dict] = {}
        self.elements: dict[str, dict] = {}
        self.order: dict[str, list[str]] = {}
        for game, types in described.items():
            self.order[game] = [name for name in types["order"] if name not in self.ported]
            self.elements |= types["elements"]
            self.types |= {kind["name"]: kind for kind in types["types"] if kind["name"] not in self.ported}
        for kind in list(self.types.values()):
            # What a component is like on an entity, with its runtime component beside it.
            for name, value in (kind.get("made") or {}).items():
                if name in self.types:
                    self.types[name]["default"] = value
            for field in kind["fields"]:
                if default := field.get("element_default"):
                    self.elements[field["element_type"]]["default"] = default[0]
        for request in engines.types("world")["requests"]:
            self.elements.pop(request["name"], None)
        paths = (ROOT / "engine/core/src/asset_path.rs").read_text()
        self.paths = {kind: name for name, kind in re.findall(r"(\w+Path) \"(an? [^\"]+)\"", paths)}
        self.paths |= {"a prefab": "PrefabPath", "a UI screen": "UiScreenPath"}
        headers = subprocess.run(
            ["grep", "-rhE", "--include=*.h", r"^struct \w+ \{|using RuntimeOf = ", "engine", "games"], cwd=engines.cpp,
            capture_output=True, text=True, check=True,
        ).stdout  # fmt: skip
        self.runtime_of = dict(
            re.findall(r"struct (\w+)Component \{\n\s*using RuntimeOf = (?:\w+::)*(\w+)Component;", headers)
        )
        # Structs of the core that are fields of components.
        self.core_structs: dict[str, str] = {}
        for file in (ROOT / "engine/core/src").glob("*.rs"):
            for name in re.findall(r"#\[derive\([^)]*Reflect\)\]\npub struct (\w+)", file.read_text()):
                self.core_structs[name] = f"plana_core::{file.stem}::{name}"
        self.enums: dict[tuple[str, ...], str] = {}
        self.nested: dict[str, str] = {}

    def enum(self, key: str, names: list[str]) -> str:
        if tuple(names) not in self.enums:
            name = key
            while name in self.types.keys() | self.elements.keys() | self.ported | set(self.enums.values()):
                name += "Choice"
            self.enums[tuple(names)] = name
        return f"choices::{self.enums[tuple(names)]}"

    def value_type(self, field: dict, schema: dict, default: Any) -> str:
        kind = field["kind"]
        if kind == "Array":
            element = field.get("element_type")
            place = "elements::" if element in self.elements and element not in self.ported else ""
            return f"Vec<{place}{element or RUST_TYPES[field['element_kind']]}>"
        if kind == "Object":
            if not schema.get("properties"):
                return f"BTreeMap<StringId, {RUST_TYPES[field['element_kind']]}>"
            name = schema.get("title") or field["key"]
            if name not in self.nested.keys() | self.types.keys() | self.core_structs.keys():
                self.nested[name] = ""
                self.nested[name] = self.struct(self.from_schema(schema, name) | {"default": default}, False)
            return name
        if kind == "Enum":
            return self.enum(field["key"], field.get("enum") or schema["enum"])
        if refusal := re.search(r"'zz' is not (.*?) path:", field.get("refuses") or ""):
            return self.paths[refusal[1]]
        return RUST_TYPES[kind]

    def from_schema(self, schema: dict, name: str) -> dict:
        """A struct in a field is known only by its schema."""
        fields = []
        for key, described in schema["properties"].items():
            member = described | described["anyOf"][0] if "anyOf" in described else described
            kinds = {"number": "Float32", "integer": "UInt32", "boolean": "Bool", "string": "String"}
            kind = kinds.get(member.get("type"), "")
            if member.get("type") == "array":
                kind = {2: "Vector2", 3: "Vector3", 4: "Vector4"}[member["maxItems"]]
            if "enum" in member:
                kind = "Enum"
            limits = member["items"] if member.get("type") == "array" else member
            flags = (("x_transient", 1), ("readOnly", 2), ("x_linear_color", 8))
            fields.append(
                {
                    "key": key, "kind": kind, "description": member.get("description", ""),
                    "enum": member.get("enum", []), "flags": sum(bit for flag, bit in flags if member.get(flag)),
                    "min": limits.get("minimum"), "max": limits.get("maximum"), "step": member.get("x_step", 0),
                    "slider_min": None, "when_set": None, "schema": described, "element_kind": "Int32",
                }
            )  # fmt: skip
        return {"name": name, "description": schema.get("description", ""), "fields": fields}

    def field(self, field: dict, default: Any, runtime_only: bool) -> str:
        schema = field["schema"]
        is_optional = "anyOf" in schema
        inner = schema["anyOf"][0] if is_optional else schema
        value_type = self.value_type(field, inner, default)
        is_float = value_type in ("f32", "f64")
        settings = []
        if is_optional:
            if default is not None:
                settings.append(f"default = Some(read({literal(json.dumps(default))}))")
            when_set = field["when_set"]
            if is_float and when_set:
                settings.append(f"when_set = {float(when_set)!r}")
            elif value_type.startswith("Vec") and any(when_set):
                settings.append(f"when_set = read::<{value_type}>({literal(json.dumps(when_set))})")
            value_type = f"Option<{value_type}>"
        elif default is not None and not is_zero(default):
            plain = {"f32", "f64", "bool", "u32", "i32", "u64", "i64"}
            text = json.dumps(float(default) if is_float else default)
            settings.append(f"default = {text if value_type in plain else f'read({literal(text)})'}")
        if not runtime_only:
            if field["flags"] & 2:
                settings.append("read_only")
            elif field["flags"] & 1:
                settings.append("transient")
            settings += [name for bit, name in FLAGS.items() if field["flags"] & bit]
        low, high = field["min"], field["max"]
        if low is not None and high is not None:
            settings.append(f"range({float(low)!r}, {float(high)!r})")
        elif low is not None:
            settings.append(f"at_least = {float(low)!r}")
        elif high is not None:
            settings.append(f"at_most = {float(high)!r}")
        if field.get("slider_min") is not None:
            settings.append(f"slider({float(field['slider_min'])!r}, {float(field['slider_max'])!r})")
        if field["step"]:
            settings.append(f"step = {float(field['step'])!r}")
        rule = field.get("replicated")
        # Only the code of the module knows how a list of its structs travels.
        if rule and not field.get("element_type"):
            owner = ["owner"] if rule["by_owner"] else []
            precision = [f"precision = {float(rule['precision'])!r}"] if rule["precision"] else []
            settings.append(f"replicated({', '.join(owner + precision)})")
        text = f"    #[doc = {literal(field['description'])}]\n" if field["description"] else ""
        text += f"    #[field({', '.join(settings)})]\n" if settings else ""
        return f"{text}    pub {snake_case(field['key'])}: {value_type},\n"

    def struct(self, kind: dict, is_component: bool) -> str:
        name = kind["name"]
        settings = []
        if is_component:
            if name in self.runtime_of:
                settings.append(f"runtime_of = {self.runtime_of[name]}")
            elif kind["runtime_only"]:
                settings.append("runtime_only")
            settings += [flag for flag in ("root_only", "fixed_at_spawn", "saved_in_game") if kind[flag]]
            if kind["requires"]:
                settings.append(f"requires({', '.join(kind['requires'])})")
            if kind["conflicts"]:
                settings.append(f"conflicts_with({', '.join(kind['conflicts'])})")
        text = f"#[doc = {literal(kind['description'])}]\n" if kind["description"] else ""
        text += f"#[derive(Clone, Debug, Reflect{', Component' if is_component else ''})]\n"
        text += f"#[component({', '.join(settings)})]\n" if settings else ""
        defaults = kind.get("default") or {}
        fields = []
        inner: dict[str, list[dict]] = {}
        for field in kind["fields"]:
            outer, dot, key = field["key"].partition(".")
            if not dot:
                fields.append(self.field(field, defaults.get(field["key"]), kind.get("runtime_only", False)))
                continue
            if outer not in inner:
                inner[outer] = []
                fields.append(f"    #[field(flatten)]\n    pub {snake_case(outer)}: {name}{outer},\n")
            inner[outer].append(field | {"key": key})
        for outer, members in inner.items():
            values = {key.partition(".")[2]: value for key, value in defaults.items() if key.startswith(f"{outer}.")}
            struct = {"name": name + outer, "description": "", "fields": members, "default": values}
            struct["runtime_only"] = kind.get("runtime_only", False)
            self.nested[name + outer] = self.struct(struct, False)
        return f"{text}pub struct {name} {{\n{''.join(fields)}}}\n"

    def write(self) -> str:
        # A module of their own, because one of them has the name of a component.
        elements = [self.struct(kind, False) for kind in self.elements.values() if kind["name"] not in self.ported]
        structs = [self.struct(kind, True) for kind in self.types.values()]
        enums = "".join(
            "    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]\n"
            f"    pub enum {name} {{\n        #[default]\n"
            + "".join(f"        {value},\n" for value in values)
            + "    }\n"
            for values, name in self.enums.items()
        )
        registrations = "".join(
            f"        {literal(game)} => {{\n"
            + "".join(f"            world.register_component::<{name}>();\n" for name in names)
            + "        }\n"
            for game, names in self.order.items()
        )
        return "\n".join(
            [
                HEADER,
                f"use plana_core::asset_path::{{{', '.join(sorted(set(self.paths.values())))}}};",
                *(f"use {path};" for path in self.core_structs.values()),
                f"pub mod choices {{\n    use plana_world::NamedEnum;\n{enums}}}\n",
                f"pub mod elements {{\n    use super::*;\n{''.join(elements)}}}\n",
                *self.nested.values(),
                *structs,
                "pub fn register(world: &mut World, module: &str) {\n    match module {\n"
                f"{registrations}        _ => {{}}\n    }}\n}}\n",
            ]
        )


def main() -> None:
    arguments = argparse.ArgumentParser(description=__doc__)
    arguments.add_argument("cpp", type=Path)
    arguments.add_argument("--out", type=Path, default=ROOT / "scratch/compare")
    options = arguments.parse_args()
    file = Path(__file__).parent / "src/game_components.rs"
    file.write_text(Writer(Engines(options.cpp, options.out)).write())
    subprocess.run(["rustfmt", "--edition", "2024", file], check=True)


if __name__ == "__main__":
    main()
