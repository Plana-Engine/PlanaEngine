#!/usr/bin/env python3
"""Checks the UI string tables of the engine content (content/localization/engine_<language>.json), of the Editor
(content/editor/localization/<language>.json) and of every game (localization/<language>.json).
Run by CTest `plana_localization_check`; standard library only.

    python3 -B scripts/check/check_localization.py            # the engine content and every games/<name>/
    python3 -B scripts/check/check_localization.py --quiet    # errors only

A game's strings are the engine's tables with the game's over them, as the UI loads them (ui::UiWorld::SetLanguage).
Errors (exit 1):
- a key a screen file (*.ui.json) names in a Text has no string in the default language;
- a key another language has that the default language lacks (a typo, or a string the default language lost);
- in the Editor, also a key a language has not translated and an "editor.<group>.<name>" in its C++ without a string.
Reported, not errors: keys another language has not translated yet (they fall back to the default language), and keys
nothing in the project's content or code names (unused).
The default language of the engine and the Editor is ui::EngineContentLanguage
(engine/ui/include/plana/ui/UiWorld.h); a game's is the
"default_language" of its plana_project.json, the engine's when it has none.
"""

import argparse
import json
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
UI_WORLD_HEADER = os.path.join(ROOT, "engine", "ui", "include", "plana", "ui", "UiWorld.h")
SOURCE_EXTENSIONS = (".json", ".cpp", ".h")


def read_engine_language(header_path=UI_WORLD_HEADER):
    """The language engine:// string tables are written in, read from the C++ constant so it has one home."""
    with open(header_path, encoding="utf-8") as header:
        match = re.search(r'EngineContentLanguage\s*=\s*"([^"]+)"', header.read())
    if match is None:
        raise SystemExit(f"error: EngineContentLanguage not found in {header_path}")
    return match.group(1)


def load_tables(content_directory, prefix=""):
    """{language: {key: string}} of content_directory/localization/<prefix><language>.json; a broken table is an
    error string instead."""
    tables = {}
    errors = []
    localization_directory = os.path.join(content_directory, "localization")
    if not os.path.isdir(localization_directory):
        return tables, errors
    for file_name in sorted(os.listdir(localization_directory)):
        if not file_name.endswith(".json") or not file_name.startswith(prefix):
            continue
        path = os.path.join(localization_directory, file_name)
        try:
            with open(path, encoding="utf-8") as table_file:
                table = json.load(table_file)
        except (OSError, ValueError) as error:
            errors.append(f"{path}: {error}")
            continue
        if not isinstance(table, dict) or not all(isinstance(value, str) for value in table.values()):
            errors.append(f"{path}: a string table is one object of keys and strings")
            continue
        tables[file_name[len(prefix) : -len(".json")]] = table
    return tables, errors


def merge_tables(engine_tables, game_tables):
    """The game's strings over the engine's, per language."""
    merged = {language: dict(table) for language, table in engine_tables.items()}
    for language, table in game_tables.items():
        merged.setdefault(language, {}).update(table)
    return merged


def walk_files(directories, skipped=""):
    for directory in directories:
        for folder, folder_names, file_names in os.walk(directory):
            folder_names[:] = [
                name
                for name in folder_names
                if name not in ("localization", "local", "cooked") and os.path.join(folder, name) != skipped
            ]
            for file_name in file_names:
                if file_name.endswith(SOURCE_EXTENSIONS):
                    yield os.path.join(folder, file_name)


def screen_text_keys(path):
    """(key, entity name) of every Text in a screen file; an unreadable file yields none (the UI load reports it)."""
    try:
        with open(path, encoding="utf-8") as screen_file:
            screen = json.load(screen_file)
    except (OSError, ValueError):
        return []
    found = []
    for entity in screen.get("entities", []) if isinstance(screen, dict) else []:
        text = entity.get("components", {}).get("Text") if isinstance(entity, dict) else None
        if isinstance(text, dict) and isinstance(text.get("key"), str):
            found.append((text["key"], entity.get("name", "")))
    return found


def check_project(name, tables, default_language, searched_directories, root, own_keys=None, prefix="", skipped=""):
    """(errors, notes) of one project: the engine, the Editor or a game, paths named relative to root, its tables named
    localization/<prefix><language>.json. Only own_keys (default: every key) can be unused: a game does not report the
    engine's keys."""
    errors = []
    notes = []
    default_table = tables.get(default_language)
    if default_table is None:
        if tables:
            table_path = f"localization/{prefix}{default_language}.json"
            errors.append(f"{name}: no string table in the default language '{default_language}' ({table_path})")
        default_table = {}

    for language, table in sorted(tables.items()):
        if language == default_language:
            continue
        for key in sorted(set(table) - set(default_table)):
            table_path = f"localization/{prefix}{language}.json"
            errors.append(f"{name}: '{key}' is in {table_path} but not in the default language '{default_language}'")
        missing = sorted(set(default_table) - set(table))
        if missing:
            notes.append(f"{name}: {len(missing)} key(s) not translated to '{language}' yet: {', '.join(missing)}")

    named = set()
    for path in walk_files(searched_directories, skipped):
        if path.endswith(".ui.json"):
            for key, entity in screen_text_keys(path):
                named.add(key)
                if key not in default_table:
                    errors.append(
                        f"{os.path.relpath(path, root)}: entity '{entity}' shows key '{key}', which the default "
                        f"language '{default_language}' has no string for"
                    )
        try:
            with open(path, encoding="utf-8") as source:
                text = source.read()
        except (OSError, UnicodeDecodeError):
            continue
        named.update(key for key in default_table if f'"{key}"' in text)
    unused = sorted(set(default_table if own_keys is None else own_keys) - named)
    if unused:
        notes.append(f"{name}: {len(unused)} key(s) nothing names: {', '.join(unused)}")
    return errors, notes


def check_editor_strings(tables, source_directory, root):
    """Errors for the strings a person would see in another language or as a bare key. Names with one dot
    (editor.save) are UiAction names."""
    keys = set().union(*tables.values()) if tables else set()
    errors = [
        f"editor: '{key}' has no string in localization/{language}.json"
        for language, table in sorted(tables.items())
        for key in sorted(keys - set(table))
    ]
    for path in walk_files([source_directory]):
        if path.endswith((".cpp", ".h")):
            with open(path, encoding="utf-8") as source:
                named = set(re.findall(r'"(editor\.\w+\.\w+)"', source.read()))
            errors += [f"{os.path.relpath(path, root)}: '{key}' has no string" for key in sorted(named - keys)]
    return errors


def read_game_language(project_directory, engine_language):
    with open(os.path.join(project_directory, "plana_project.json"), encoding="utf-8") as descriptor:
        return json.load(descriptor).get("default_language", engine_language)


def check_repository(root=ROOT):
    """(errors, notes) of the engine content and every game under root."""
    engine_language = read_engine_language(os.path.join(root, os.path.relpath(UI_WORLD_HEADER, ROOT)))
    engine_content = os.path.join(root, "content")
    engine_tables, errors = load_tables(engine_content, "engine_")
    editor_content = os.path.join(engine_content, "editor")
    engine_errors, notes = check_project(
        "engine",
        engine_tables,
        engine_language,
        [engine_content, os.path.join(root, "engine")],
        root,
        prefix="engine_",
        skipped=editor_content,
    )
    errors += engine_errors
    editor_tables, table_errors = load_tables(editor_content)
    editor_errors, editor_notes = check_project(
        "editor", editor_tables, engine_language, [editor_content, os.path.join(root, "tools", "editor")], root
    )
    errors += table_errors + editor_errors
    errors += check_editor_strings(editor_tables, os.path.join(root, "tools", "editor"), root)
    notes += editor_notes
    games_directory = os.path.join(root, "games")
    for game in sorted(os.listdir(games_directory)) if os.path.isdir(games_directory) else []:
        project_directory = os.path.join(games_directory, game)
        if not os.path.isfile(os.path.join(project_directory, "plana_project.json")):
            continue
        game_tables, table_errors = load_tables(os.path.join(project_directory, "content"))
        errors += table_errors
        game_errors, game_notes = check_project(
            game,
            merge_tables(engine_tables, game_tables),
            read_game_language(project_directory, engine_language),
            [project_directory],
            root,
            own_keys=set(game_tables.get(read_game_language(project_directory, engine_language), {})),
        )
        errors += game_errors
        notes += game_notes
    return errors, notes


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--quiet", action="store_true", help="print errors only")
    arguments = parser.parse_args(argv)
    errors, notes = check_repository()
    if not arguments.quiet:
        for note in notes:
            print(f"note: {note}")
    for error in errors:
        print(f"error: {error}", file=sys.stderr)
    if errors:
        print(f"check_localization: {len(errors)} error(s)", file=sys.stderr)
        return 1
    print("check_localization: string tables OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
