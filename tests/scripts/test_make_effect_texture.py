#!/usr/bin/env python3
"""Test for the recipes of scripts/content/make_effect_texture.py: each gives every value that its kind needs and no
other, so that an old recipe still runs after a value was added or renamed. Running one needs packages and minutes, so
no test does it. Standard library only."""

import ast
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RECIPES = ROOT / "scripts" / "content" / "effect_recipes"
KIT = ROOT / "scripts" / "content" / "effect_kit"


def read_kinds():
    """The fields of every dataclass in the kit, and whether each must be given."""
    kinds = {}
    for path in KIT.glob("*.py"):
        for node in ast.parse(path.read_text(encoding="utf-8")).body:
            if isinstance(node, ast.ClassDef) and node.decorator_list:
                fields = [field for field in node.body if isinstance(field, ast.AnnAssign)]
                kinds[node.name] = {field.target.id: field.value is None for field in fields}
    return kinds


class EffectRecipesTest(unittest.TestCase):
    def test_recipes_give_the_values_of_their_kind(self):
        kinds = read_kinds()
        recipes = sorted(RECIPES.glob("*.py"))
        self.assertTrue(recipes)
        for path in recipes:
            tree = ast.parse(path.read_text(encoding="utf-8"))
            values = {node.targets[0].id: node.value for node in tree.body if isinstance(node, ast.Assign)}
            with self.subTest(recipe=path.stem):
                self.assertTrue((ROOT / ast.literal_eval(values["CONTENT"])).is_dir())
                self.assertIsInstance(values["RECIPE"], ast.Call)
            for call in ast.walk(tree):
                if not isinstance(call, ast.Call):
                    continue
                fields = kinds[call.func.id]
                given = {keyword.arg for keyword in call.keywords}
                with self.subTest(recipe=path.stem, kind=call.func.id):
                    self.assertEqual(given - fields.keys(), set())
                    self.assertEqual({name for name, needed in fields.items() if needed} - given, set())


if __name__ == "__main__":
    unittest.main()
