#!/usr/bin/env python3
"""Starts a new game: copies games/template_3d (ground, sun and sky, first-person camera, a character spawned at the
PlayerStart) to games/<name> and renames it, and writes the system order that tests/games/TestGameSystemOrder.cpp
expects of it.

    python3 -B scripts/dev/new_game.py my_game                        # display name "my_game"
    python3 -B scripts/dev/new_game.py my_game --display-name "내 게임"

The copy builds on the next CMake configure like every games/*/plana_project.json, and CI builds, packages, tests
and runs it with no manual lists to edit.
Every file of the copy says the new name instead of template_3d (folders, file names, C++ namespace and class, module
target, executable, system names, required_game_module); its plana_project.json description is left empty.
"""

import argparse
import json
import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
TEMPLATE_NAME = "template_3d"
TEMPLATE_CLASS_PREFIX = "Template3d"
TEMPLATE_DISPLAY_NAME = "빈 게임"
NAME_PATTERN = re.compile(r"^[a-z][a-z0-9_]*$")
WINDOWS_DEVICES = {
    "con",
    "prn",
    "aux",
    "nul",
    *(f"{port}{number}" for port in ("com", "lpt") for number in range(1, 10)),
}
CPP_KEYWORDS = set(
    """
    alignas alignof and and_eq asm auto bitand bitor bool break case catch char char8_t char16_t char32_t class compl
    concept const consteval constexpr constinit const_cast continue co_await co_return co_yield decltype default delete
    do double dynamic_cast else enum explicit export extern false float for friend goto if inline int long mutable
    namespace new noexcept not not_eq nullptr operator or or_eq private protected public register reinterpret_cast
    requires return short signed sizeof static static_assert static_cast struct switch template this thread_local throw
    true try typedef typeid typename union unsigned using virtual void volatile wchar_t while xor xor_eq
    """.split()
)


def class_prefix(name: str) -> str:
    """snake_case -> PascalCase, the way the module class is named (template_3d -> Template3d)."""
    return "".join(part[:1].upper() + part[1:] for part in name.split("_"))


def explain_reserved(name: str) -> str | None:
    """Why no game can have this name, although it is spelled right."""
    if name in CPP_KEYWORDS:
        return "is a C++ keyword, and the name becomes a C++ namespace"
    if name in WINDOWS_DEVICES:
        return "is the name of a Windows device, so Windows makes no folder of that name"
    if any((REPO_ROOT / folder / name).is_dir() for folder in ("engine", "tools")):
        return f"is taken: plana_{name} is a part of the engine"
    return None


def renamed(text: str, name: str, display_name: str) -> str:
    text = text.replace(TEMPLATE_NAME, name).replace(TEMPLATE_CLASS_PREFIX, class_prefix(name))
    return text.replace(TEMPLATE_DISPLAY_NAME, display_name)


def renamed_system_order(text: str, name: str) -> str:
    """The template's order file for the new names, sorted again as the test writes it: stages keep their order, the
    systems of a stage and the reasons of a system go by name."""
    stages = {}
    systems = []
    for line in renamed(text, name, "").splitlines():
        if line.startswith(" "):
            systems[-1][1].append(line)
        else:
            systems = stages.setdefault(line.split(" ", 1)[0], [])
            systems.append((line, []))
    return "".join(
        "\n".join([system, *sorted(reasons)]) + "\n"
        for systems in stages.values()
        for system, reasons in sorted(systems, key=lambda entry: "\n".join([entry[0], *sorted(entry[1])]))
    )


def create_game(games_root: Path, orders_root: Path, name: str, display_name: str) -> Path:
    """Copies games_root/template_3d to games_root/<name> and its file in orders_root, renamed; returns the new
    folder."""
    if not NAME_PATTERN.match(name) or name == TEMPLATE_NAME:
        raise ValueError(f"'{name}' must be a new snake_case name (it becomes a folder, a C++ namespace and an exe)")
    reserved = explain_reserved(name)
    if reserved is not None:
        raise ValueError(f"'{name}' {reserved}")
    template = games_root / TEMPLATE_NAME
    target = games_root / name
    if target.exists():
        raise ValueError(f"{target} already exists")
    for source in sorted(template.rglob("*")):
        relative = source.relative_to(template)
        if not source.is_file() or relative.parts[:2] in (("content", "cooked"), ("content", "local")):
            continue
        destination = target / renamed(relative.as_posix(), name, display_name)
        destination.parent.mkdir(parents=True, exist_ok=True)
        is_json = source.suffix == ".json"
        shown_name = json.dumps(display_name, ensure_ascii=False)[1:-1] if is_json else display_name
        text = renamed(source.read_text(encoding="utf-8"), name, shown_name)
        if relative.as_posix() == "plana_project.json":
            text = re.sub(r'"description": ".*"', '"description": ""', text)
        destination.write_text(text, encoding="utf-8", newline="\n")
    order = (orders_root / f"{TEMPLATE_NAME}.txt").read_text(encoding="utf-8")
    (orders_root / f"{name}.txt").write_text(renamed_system_order(order, name), encoding="utf-8", newline="\n")
    return target


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("name", help="snake_case game name: games/<name>, plana_<name> executable")
    parser.add_argument("--display-name", help="name shown in the launcher (default: the game name)")
    arguments = parser.parse_args()
    try:
        target = create_game(
            REPO_ROOT / "games",
            REPO_ROOT / "tests" / "games" / "system_order",
            arguments.name,
            arguments.display_name or arguments.name,
        )
    except ValueError as error:
        print(f"new_game.py: {error}", file=sys.stderr)
        return 1
    print(f"created {target.relative_to(REPO_ROOT).as_posix()}; configure CMake again to build plana_{arguments.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
