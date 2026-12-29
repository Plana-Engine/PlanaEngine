#!/usr/bin/env python3
"""Committed scenes hold only prefab instances.

The scene loader still accepts entities written inline (a scratch scene, a scene a tool writes), but a committed scene
places prefabs: each entry in its entity files is an instance root with Prefab, Transform, ChildOf and reference fields
only. Turn an inline entity into a prefab file with the engine command prefab_create.
"""

import json
import os
import unittest
from pathlib import Path

REPOSITORY = Path(os.path.dirname(os.path.abspath(__file__))).parent.parent
SCENE_FOLDERS = ["engine/content", "tests", "samples"]


def committed_entity_files() -> list[Path]:
    files = []
    for folder in SCENE_FOLDERS:
        for path in sorted((REPOSITORY / folder).rglob("*.entity.json")):
            relative = path.relative_to(REPOSITORY).as_posix()
            if relative.startswith("engine/content/local/"):
                continue  # Local-only content is never committed (AGENTS.md rule `local-only-content`).
            files.append(path)
    return files


class CommittedScenesTest(unittest.TestCase):
    def test_every_entity_is_a_prefab_instance(self):
        files = committed_entity_files()
        self.assertTrue(files, "no committed entity files found")
        for path in files:
            entities = json.loads(path.read_text(encoding="utf-8"))["entities"]
            inline = [
                entity.get("name", entity.get("uuid")) for entity in entities if "Prefab" not in entity["components"]
            ]
            with self.subTest(file=path.relative_to(REPOSITORY).as_posix()):
                self.assertEqual(
                    inline,
                    [],
                    "entities written inline; the engine command prefab_create turns each into a prefab instance",
                )


if __name__ == "__main__":
    unittest.main()
