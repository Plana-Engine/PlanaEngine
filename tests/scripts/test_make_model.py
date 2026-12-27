#!/usr/bin/env python3
"""Test for the model recipes of scripts/content/make_model.py (CTest `plana_make_model_test`): their models are
committed, and the scripts that use Blender, which are GPL, stay out of everything we hand out. Running a recipe needs
Blender and minutes, so no test does it."""

import ast
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RECIPES = ROOT / "scripts" / "content" / "model_recipes"
GPL_MARK = "SPDX-License-Identifier: GPL-3.0-or-later"
GPL_FOLDER = "scripts/content/"  # neither a release nor a game package takes files from here


def imported_modules(source):
    for node in ast.walk(ast.parse(source)):
        if isinstance(node, ast.Import):
            yield from (name.name.split(".")[0] for name in node.names)
        elif isinstance(node, ast.ImportFrom) and node.level == 0:
            yield node.module.split(".")[0]


def constant(path, name):
    for node in ast.parse(path.read_text(encoding="utf-8")).body:
        if isinstance(node, ast.Assign) and node.targets[0].id == name:
            return ast.literal_eval(node.value)
    raise AssertionError(f"{path} has no {name}")


class MakeModelTest(unittest.TestCase):
    def test_every_recipe_has_its_model(self):
        recipes = sorted(RECIPES.glob("*.py"))
        self.assertTrue(recipes)
        for recipe in recipes:
            with self.subTest(recipe=recipe.stem):
                models = ROOT / "games" / constant(recipe, "GAME") / "content" / "models"
                model = models / recipe.stem / f"{recipe.stem}.glb"
                self.assertTrue(model.is_file(), f"run scripts/content/make_model.py {recipe.stem} and commit {model}")

    def test_scripts_that_use_blender_are_marked_gpl_and_never_handed_out(self):
        listing = subprocess.run(
            ["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard", "--", "*.py"],
            cwd=ROOT,
            check=True,
            capture_output=True,
            encoding="utf-8",
        )
        found = 0
        for name in filter(None, listing.stdout.split("\0")):
            path = ROOT / name
            if not path.is_file():
                continue
            source = path.read_text(encoding="utf-8")
            if GPL_MARK not in source and not {"bpy", "bmesh", "mathutils", "model_kit"} & set(
                imported_modules(source)
            ):
                continue
            if path == Path(__file__).resolve():
                continue
            found += 1
            with self.subTest(script=name):
                self.assertIn(GPL_MARK, source, "it uses Blender, which is GPL, so it needs this line too")
                self.assertTrue(name.startswith(GPL_FOLDER), f"keep it in {GPL_FOLDER}: releases contain other folders")
        self.assertGreater(found, 0)


if __name__ == "__main__":
    unittest.main()
