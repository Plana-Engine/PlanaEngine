#!/usr/bin/env python3
"""Committed scenes hold only prefab instances (CTest `plana_committed_scenes_are_prefab_instances_test`).

The scene loader still accepts entities written inline (a scratch scene, a scene a tool writes), but a committed scene
places prefabs: each entry is an instance root with Prefab, Transform, ChildOf and reference fields only. Move inline
entities into prefabs with scripts/content/migrate_scenes.py --into-prefabs.
"""

import json
import os
import unittest
from pathlib import Path

REPOSITORY = Path(os.path.dirname(os.path.abspath(__file__))).parent.parent
SCENE_FOLDERS = ["content", "tests", "games"]


def committed_scenes() -> list[Path]:
    scenes = []
    for folder in SCENE_FOLDERS:
        for path in sorted((REPOSITORY / folder).rglob("*.scene.json")):
            relative = path.relative_to(REPOSITORY).as_posix()
            if relative.startswith("content/local/") or "/build/" in f"/{relative}":
                continue  # Local-only content is never committed (AGENTS.md rule `local-only-content`).
            scenes.append(path)
    return scenes


class CommittedScenesTest(unittest.TestCase):
    def test_every_entity_is_a_prefab_instance(self):
        scenes = committed_scenes()
        self.assertTrue(scenes, "no committed scenes found")
        for path in scenes:
            entities = json.loads(path.read_text(encoding="utf-8")).get("entities", [])
            inline = [
                entity.get("name", entity.get("uuid")) for entity in entities if "Prefab" not in entity["components"]
            ]
            with self.subTest(scene=path.relative_to(REPOSITORY).as_posix()):
                self.assertEqual(
                    inline,
                    [],
                    "entities written inline; move them into prefabs with "
                    "python scripts/content/migrate_scenes.py --into-prefabs <scene>",
                )


if __name__ == "__main__":
    unittest.main()
