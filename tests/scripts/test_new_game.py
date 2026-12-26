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
        self.orders = Path(self.folder.name) / "system_order"
        self.orders.mkdir()
        shutil.copy(REPO_ROOT / "tests" / "games" / "system_order" / f"{new_game.TEMPLATE_NAME}.txt", self.orders)
        shutil.copytree(REPO_ROOT / "games" / new_game.TEMPLATE_NAME, self.games / new_game.TEMPLATE_NAME)

    def tearDown(self):
        self.folder.cleanup()

    def test_the_copy_names_only_the_new_game(self):
        target = new_game.create_game(self.games, self.orders, "space_race", "우주 경주")
        files = sorted(path for path in target.rglob("*") if path.is_file())
        self.assertIn(target / "include" / "plana" / "games" / "space_race" / "SpaceRaceModule.h", files)
        self.assertIn(target / "src" / "SpaceRaceModule.cpp", files)
        for path in files:
            text = path.read_text(encoding="utf-8")
            for old in ("template_3d", "Template3d", "빈 게임"):
                self.assertNotIn(old, path.as_posix())
                self.assertNotIn(old, text, path)
        project = json.loads((target / "plana_project.json").read_text(encoding="utf-8"))
        self.assertEqual(project["name"], "space_race")
        self.assertEqual(project["display_name"], "우주 경주")
        self.assertEqual(project["executable"], "plana_space_race")
        self.assertEqual(project["module_class"], "plana::games::space_race::SpaceRaceModule")
        self.assertEqual(project["description"], "")

    def test_writes_the_system_order_of_the_new_game(self):
        new_game.create_game(self.games, self.orders, "a_race", "a_race")
        lines = (self.orders / "a_race.txt").read_text(encoding="utf-8").splitlines()
        systems = [line for line in lines if line.startswith("Input ")]
        self.assertEqual(systems, sorted(systems))
        self.assertIn("Input a_race.spawn_player", systems)
        self.assertFalse([line for line in lines if "template_3d" in line])

    def test_a_display_name_with_quotes_stays_readable_json(self):
        display_name = 'The "Last" C:\\new Game'
        target = new_game.create_game(self.games, self.orders, "space_race", display_name)
        project = json.loads((target / "plana_project.json").read_text(encoding="utf-8"))
        self.assertEqual(project["display_name"], display_name)

    def test_refuses_a_name_the_build_cannot_take(self):
        for name in ("render", "editor", "class", "con"):
            with self.assertRaises(ValueError):
                new_game.create_game(self.games, self.orders, name, name)
            self.assertFalse((self.games / name).exists())

    def test_refuses_a_bad_or_taken_name(self):
        for name in ("SpaceRace", "space-race", "2d_game", "template_3d"):
            with self.assertRaises(ValueError):
                new_game.create_game(self.games, self.orders, name, name)
        new_game.create_game(self.games, self.orders, "space_race", "space_race")
        with self.assertRaises(ValueError):
            new_game.create_game(self.games, self.orders, "space_race", "space_race")


if __name__ == "__main__":
    unittest.main()
