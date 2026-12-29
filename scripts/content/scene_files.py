"""The files of a scene, as engine/core/src/scene_files.rs has them: yard.scene.json, and in yard.scene/ one file for
each entity without a parent."""

import json
from pathlib import Path


def _entity_files(scene: Path) -> list[Path]:
    return sorted(scene.with_suffix("").glob("*.entity.json"))


def read_entities(scene: Path) -> list[dict]:
    files = _entity_files(scene)
    return [entity for file in files for entity in json.loads(file.read_text(encoding="utf-8"))["entities"]]


def write_scene(scene: Path, name: str, entities: list[dict]) -> None:
    """Only for entities without parents whose names are different and allowed as file names."""
    folder = scene.with_suffix("")
    folder.mkdir(parents=True, exist_ok=True)
    for file in _entity_files(scene):
        file.unlink()
    scene.write_text(json.dumps({"schema_version": 5, "scene_name": name}), encoding="utf-8")
    for entity in entities:
        file = folder / f"{entity['name']}.entity.json"
        file.write_text(json.dumps({"entities": [entity]}), encoding="utf-8")
