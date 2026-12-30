#!/usr/bin/env python3
"""Test for scripts/content/make_model.py: the models of the recipes are committed, and of the scripts that use Blender,
which are GPL, only the model maker is handed out. Running a recipe needs Blender and minutes, so no test does it."""

import ast
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GPL_MARK = "SPDX-License-Identifier: GPL-3.0-or-later"
# A release takes only the model maker from these, and a game package nothing.
GPL_FOLDERS = ("scripts/content/", "samples/showcase/model_recipes/")


def imported_modules(source):
    for node in ast.walk(ast.parse(source)):
        if isinstance(node, ast.Import):
            yield from (name.name.split(".")[0] for name in node.names)
        elif isinstance(node, ast.ImportFrom) and node.level == 0:
            yield node.module.split(".")[0]


class MakeModelTest(unittest.TestCase):
    def test_every_recipe_has_its_model(self):
        recipes = sorted(ROOT.glob("samples/*/model_recipes/*.py"))
        self.assertTrue(recipes)
        for recipe in recipes:
            with self.subTest(recipe=recipe.stem):
                model = recipe.parents[1] / "content" / "models" / recipe.stem / f"{recipe.stem}.glb"
                self.assertTrue(model.is_file(), f"run scripts/content/make_model.py with {recipe} and commit {model}")

    def test_scripts_that_use_blender_are_marked_gpl_and_stay_in_their_folders(self):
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
                self.assertTrue(name.startswith(GPL_FOLDERS), f"keep it in {GPL_FOLDERS}, apart from the engine")
        self.assertGreater(found, 0)


if __name__ == "__main__":
    unittest.main()
