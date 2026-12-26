#!/usr/bin/env python3
"""Rewrite old scenes, prefabs and other content files to the current format, after saving a backup.

CI never sees the gitignored scenes under content/local/, so a format change cannot update them in its own commit.
scripts/dev/smoke_scenes.ps1 (which scripts/dev/build.ps1 runs after every build) calls this on each local scene that no
longer loads. This is the only scene migrator: a change that renames or removes a reflected field, or changes the scene
format in another way, adds its step here in the same commit. A step is deleted once every committed file has passed it
and no uncommitted old file is left.

    python scripts/content/migrate_scenes.py content/local/scenes
    python scripts/content/migrate_scenes.py path/to/file.scene.json

The same keys in the Editor's own settings: pass it the editor_preferences.json of the person.
"""

from __future__ import annotations

import functools
import json
import re
import shutil
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "check"))
from format_json import to_canonical_text  # noqa: E402

INPUT_BINDINGS_NAME = "input_bindings.json"

ROOT = Path(__file__).resolve().parents[2]
BACKUP_ROOT = ROOT / "scratch" / "scene_backups"

# {component: {old JSON key: new key, or None when the field was removed}}
RENAMED_FIELDS: dict[str, dict[str, str | None]] = {}

# {component: {JSON key: {old enum value: new value}}}
RENAMED_VALUES: dict[str, dict[str, dict[str, str]]] = {}


def rename_fields(scene: dict) -> None:
    for entity in scene.get("Entities", []):
        for component, fields in entity.get("Components", {}).items():
            for old_key, new_key in RENAMED_FIELDS.get(component, {}).items():
                if old_key not in fields:
                    continue
                value = fields.pop(old_key)
                if new_key is not None:
                    fields.setdefault(new_key, value)


def rename_values(scene: dict) -> None:
    for entity in scene.get("Entities", []):
        for component, fields in entity.get("Components", {}).items():
            for key, values in RENAMED_VALUES.get(component, {}).items():
                if fields.get(key) in values:
                    fields[key] = values[fields[key]]


CURRENT_SCHEMA_VERSION = 5  # world::SceneSerializer::CurrentSchemaVersion


def check_schema_version(scene: dict) -> None:
    """Every older SchemaVersion has been migrated away; a file still on one is reported, not guessed at."""
    version = scene.get("SchemaVersion", CURRENT_SCHEMA_VERSION)
    if version != CURRENT_SCHEMA_VERSION:
        raise ValueError(
            f"scene SchemaVersion {version!r} is not {CURRENT_SCHEMA_VERSION}; its migration steps were deleted"
        )


def migrate_input_bindings(bindings: dict) -> None:
    """Axis 'use_*' switches became the 'sources' list; the context a player's input is read in left the file for the
    Player component."""
    bindings.pop("active_context", None)
    for context in bindings.get("contexts", {}).values():
        for axis in context.get("axes", {}).values():
            for name in ("move_axis_x", "move_axis_y", "left_trigger", "right_trigger", "left_stick_x", "left_stick_y"):
                if axis.pop(f"use_{name}", False):
                    axis.setdefault("sources", []).append(name.title().replace("_", ""))


# Values under these keys are maps whose keys are names a person chose (a state, a style, a bone), not C++ names.
MAPS_BY_CHOSEN_NAME = {
    "Actions",
    "Args",
    "Axes",
    "Bindings",
    "ButtonStyles",
    "CheckboxStyles",
    "Contexts",
    "HumanoidBones",
    "Palette",
    "PanelStyles",
    "ScrollBarStyles",
    "Shortcuts",
    "SliderStyles",
    "States",
    "TextInputStyles",
    "TextStyles",
    "UpperBodyLayers",
}
# A field of a struct inside a component is written with its struct: margin_left is C++ Margin.Left.
STRUCT_FIELDS = re.compile(
    r"^(advanced|ao|asphalt|block|bloom|border|character|color_grading|concrete|default|dirt|fog|gi|glass|grass|gravel"
    r"|ice|margin|metal|motion_blur|padding|ramp_cloth|ramp_default|ramp_hair|ramp_metal|ramp_skin|rubber|sand"
    r"|screen_effects|screen_reflection|shading|simulation|tone_curve|water|wind|wood)_(.+)$"
)
PLAIN_FIELDS = {
    "bloom_diffusion_mips_rendered",
    "bloom_mip_capacity",
    "bloom_mips_rendered",
    "border_color",
    "border_pixels",
    "border_radius_pixels",
    "character_mass_kg",
    "color_grading_applied",
    "default_language",
    "default_scene",
    "motion_blur_rendered",
    "padding_pixels",
    "shading_model",
    "simulation_paused",
    "water_flow_key",
    "water_surface",
    "water_velocity_mps",
    "wind_scale",
}
WORDS = {"matcap": "MatCap", "tpose": "TPose"}
SNAKE_CASE = re.compile(r"[a-z][a-z0-9]*(_[a-z0-9]+)*")


def cpp_name(key: str) -> str:
    """mesh_asset_path is MeshAssetPath; a name that is not snake_case stays as it is."""
    if not SNAKE_CASE.fullmatch(key):
        return key
    grouped = STRUCT_FIELDS.match(key) if key not in PLAIN_FIELDS else None
    parts = grouped.groups() if grouped is not None else [key]
    return ".".join("".join(WORDS.get(word, word.capitalize()) for word in part.split("_")) for part in parts)


def name_bound_field(source: str) -> str:
    """The two ends of a UI binding: Hud.panel_style is Hud.PanelStyle; the name of a text argument stays."""
    owner, dot, field = source.partition(".")
    if field.lower().startswith("args."):
        return f"{owner}.Args.{field[5:]}"
    return owner + dot + cpp_name(field) if dot else source


def name_keys_like_cpp(value: object, chosen_names: bool = False) -> object:
    """JSON keys are the C++ field names: mesh_asset_path became MeshAssetPath."""
    if isinstance(value, list):
        return [name_keys_like_cpp(item) for item in value]
    if not isinstance(value, dict):
        return value
    named = {}
    for key, item in value.items():
        name = key if chosen_names else cpp_name(key)
        if name in ("From", "To") and isinstance(item, str):
            item = name_bound_field(item)
        elif name == "Path" and isinstance(item, str) and item.startswith("/"):
            item = "/".join(cpp_name(part) for part in item.split("/"))
        named[name] = name_keys_like_cpp(item, name in MAPS_BY_CHOSEN_NAME)
    return named


MODEL_PART = r"/(?:mesh_|anim_|mat_|tex_|orm_mat_|skeleton|avatar)"


@functools.cache
def cooked_paths(content: Path, root: str) -> tuple[re.Pattern[str], dict[str, str]]:
    """A pattern of the old paths of the cooked files in `content`, which left the extension out, and the new ones."""
    renamed = {}
    models = set()
    for file in content.rglob("*"):
        relative = file.relative_to(content).as_posix()
        match = re.fullmatch(
            r"(.+?)(\.material\.json|\.water\.json|\.(?:gltf|glb|vrm|fbx|png|jpg|jpeg|tga|hdr|ies|mp4|mov|webm|mkv))",
            relative,
        )
        if match is None or relative.startswith(("local/", "cooked/")):
            continue
        old = match[1]
        folder, _, name = old.rpartition("/")
        if root == "engine://" and folder.startswith(("models/", "editor/models/", "skies/")):
            if folder.rpartition("/")[2] != name:
                continue
            old = folder
        renamed[root + old] = root + relative
        if match[2] in (".gltf", ".glb", ".vrm", ".fbx", ".water.json"):
            models.add(root + old)
    parts = [
        re.escape(old) + (f"(?={MODEL_PART}|/surface|(?![\\w./-]))" if old in models else r"(?![\w./-])")
        for old in sorted(renamed, key=len, reverse=True)
    ]
    return re.compile("|".join(parts) or r"(?!)"), renamed


def name_files_with_extension(value: object, contents: list[tuple[Path, str]]) -> object:
    """A cooked asset's path is its file's own path: engine://decals/arrow became engine://decals/arrow.png."""
    if isinstance(value, dict):
        return {key: name_files_with_extension(item, contents) for key, item in value.items()}
    if isinstance(value, list):
        return [name_files_with_extension(item, contents) for item in value]
    if isinstance(value, str):
        for content, root in contents:
            pattern, renamed = cooked_paths(content, root)
            value = pattern.sub(lambda match, names=renamed: names[match[0]], value)
    return value


def contents_of(path: Path) -> list[tuple[Path, str]]:
    """The content folders the paths in the file name: the engine's, and the game's that holds the file."""
    found = [(ROOT / "content", "engine://")]
    for folder in path.resolve().parents:
        if folder.name == "content" and folder != ROOT / "content":
            found.append((folder, "game://"))
            break
    return found


STEPS = [
    check_schema_version,
    rename_fields,
    rename_values,
]


CONTENT_FILES = re.compile(
    r"\.(animgraph|behavior|cook|material|particle|playtest|prefab|scene|sequence|soundcue|ui|variant|water)\.json$"
)
OTHER_CONTENT_FILES = ("styles.json", "default_styles.json", "plana_project.json", INPUT_BINDINGS_NAME)


def is_content_file(path: Path) -> bool:
    """A file with C++ names as keys; the keys of a string table are not, and other programs' files are not ours."""
    return (
        CONTENT_FILES.search(path.name) is not None
        or path.name in OTHER_CONTENT_FILES
        or (path.parent.name == "tuning")
    )


def migrate(path: Path, backup_directory: Path) -> bool:
    text = path.read_text(encoding="utf-8")
    scene = json.loads(text)
    before = json.dumps(scene, sort_keys=True)
    if path.name == INPUT_BINDINGS_NAME:
        migrate_input_bindings(scene)
    scene = name_keys_like_cpp(scene)
    if path.name.endswith((".scene.json", ".prefab.json")):
        for step in STEPS:
            step(scene)
    scene = name_files_with_extension(scene, contents_of(path))
    if json.dumps(scene, sort_keys=True) == before:
        return False
    absolute = path.resolve()
    relative = absolute.relative_to(ROOT) if absolute.is_relative_to(ROOT) else Path(absolute.name)
    backup = backup_directory / relative
    backup.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(path, backup)
    path.write_text(to_canonical_text(scene), encoding="utf-8", newline="\n")
    return True


def main(argv: list[str]) -> int:
    if not argv:
        print(__doc__)
        return 2
    backup_directory = BACKUP_ROOT / time.strftime("%Y%m%d_%H%M%S")
    changed = 0
    for arg in argv:
        root = Path(arg)
        files = sorted(path for path in root.rglob("*.json") if is_content_file(path)) if root.is_dir() else [root]
        for path in files:
            try:
                migrated = migrate(path, backup_directory)
                if migrated:
                    print(f"migrated {path}")
                    changed += 1
            except (OSError, ValueError) as error:
                print(f"skipped {path}: {error}", file=sys.stderr)
    if changed:
        print(f"{changed} file(s) migrated, originals in {backup_directory}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
