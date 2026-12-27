#!/usr/bin/env python3
"""Test for scripts/dev/new_game.py: a copy of games/template_3d names only the new game."""

import json
import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts", "dev"))
import new_game  # noqa: E402

REPO_ROOT = Path(__file__).resolve().parent.parent.parent


class NewGameTest(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.games = Path(self.folder.name) / "games"
        shutil.copytree(REPO_ROOT / "games" / new_game.TEMPLATE_NAME, self.games / new_game.TEMPLATE_NAME)

    def tearDown(self):
        self.folder.cleanup()

    def test_the_copy_names_only_the_new_game(self):
        target = new_game.create_game(self.games, "space_race", "우주 경주")
        files = sorted(path for path in target.rglob("*") if path.is_file())
        self.assertIn("pub struct SpaceRace;", (target / "src" / "lib.rs").read_text(encoding="utf-8"))
        self.assertIn('name = "space_race"', (target / "Cargo.toml").read_text(encoding="utf-8"))
        for path in files:
            text = path.read_text(encoding="utf-8")
            for old in ("template_3d", "Template3d", "빈 게임"):
                self.assertNotIn(old, path.as_posix())
                self.assertNotIn(old, text, path)
        project = json.loads((target / "plana_project.json").read_text(encoding="utf-8"))
        self.assertEqual(project["Name"], "space_race")
        self.assertEqual(project["DisplayName"], "우주 경주")
        self.assertEqual(project["Executable"], "plana_space_race")
        self.assertEqual(project["Description"], "")

    def test_the_reviewed_order_of_the_systems_is_sorted_for_the_new_name(self):
        target = new_game.create_game(self.games, "arena", "arena")
        order = (target / "tests" / "system_order.txt").read_text(encoding="utf-8")
        systems = [line for line in order.splitlines() if not line.startswith(" ")]
        self.assertEqual(systems, sorted(systems))
        self.assertIn("Input arena.spawn_players", systems)
        template = (self.games / new_game.TEMPLATE_NAME / "tests" / "system_order.txt").read_text(encoding="utf-8")
        self.assertEqual(new_game.sorted_systems(template), template)

    def test_a_display_name_with_quotes_stays_readable_json(self):
        display_name = 'The "Last" C:\\new Game'
        target = new_game.create_game(self.games, "space_race", display_name)
        project = json.loads((target / "plana_project.json").read_text(encoding="utf-8"))
        self.assertEqual(project["DisplayName"], display_name)

    def test_refuses_a_name_the_build_cannot_take(self):
        for name in ("render", "editor", "struct", "core", "con"):
            with self.assertRaises(ValueError):
                new_game.create_game(self.games, name, name)
            self.assertFalse((self.games / name).exists())

    def test_refuses_a_bad_or_taken_name(self):
        for name in ("SpaceRace", "space-race", "2d_game", "template_3d"):
            with self.assertRaises(ValueError):
                new_game.create_game(self.games, name, name)
        new_game.create_game(self.games, "space_race", "space_race")
        with self.assertRaises(ValueError):
            new_game.create_game(self.games, "space_race", "space_race")


if __name__ == "__main__":
    unittest.main()
