#!/usr/bin/env python3
"""Test for scripts/content/entity_uuid.py: the uuid of an entity without "uuid" in its file is
core::Uuid::FromName(name).

The expected texts come from the engine (tests/world/TestSceneSerializer.cpp checks the first one there too).
"""

import os
import sys
import unittest

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts", "content"))
import entity_uuid  # noqa: E402


class EntityUuidTest(unittest.TestCase):
    def test_matches_the_engine(self):
        self.assertEqual(entity_uuid.uuid_from_name("Lobby"), "e1dec2c7-2bcb-5693-9859-a75c67bec62f")
        self.assertEqual(entity_uuid.uuid_from_name("한글 Door_1"), "75760a4e-9233-5b6f-9dc9-4976aa02680c")

    def test_a_written_uuid_wins(self):
        self.assertEqual(entity_uuid.entity_uuid({"name": "Lobby", "uuid": "x"}), "x")
        self.assertEqual(entity_uuid.entity_uuid({"name": "Lobby"}), "e1dec2c7-2bcb-5693-9859-a75c67bec62f")
        self.assertEqual(
            entity_uuid.entity_uuid({"name": "root"}, "game://ui/hud.ui.json#"),
            entity_uuid.uuid_from_name("game://ui/hud.ui.json#root"),
        )


if __name__ == "__main__":
    unittest.main()
