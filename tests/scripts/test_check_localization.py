#!/usr/bin/env python3
"""Test for scripts/check/check_localization.py (CTest `plana_check_localization_test`): string table errors and notes
on a made-up repository, and the repository's own tables pass. Standard library only."""

import json
import os
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts", "check"))
import check_localization  # noqa: E402


def write(root, relative_path, content):
    path = os.path.join(root, relative_path)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as output:
        output.write(content if isinstance(content, str) else json.dumps(content, ensure_ascii=False))


def make_repository(root, game_language=None):
    write(
        root,
        "engine/ui/include/plana/ui/UiWorld.h",
        'inline constexpr std::string_view EngineContentLanguage = "ko";\n',
    )
    write(root, "content/localization/engine_ko.json", {"menu.start": "시작"})
    write(root, "content/localization/engine_en.json", {"menu.start": "Start"})
    write(root, "engine/ui/src/Menu.cpp", 'const char* Key = "menu.start";\n')
    descriptor = {"name": "forest"}
    if game_language is not None:
        descriptor["default_language"] = game_language
    write(root, "games/forest/plana_project.json", descriptor)
    write(root, "games/forest/content/localization/ko.json", {"hud.ammo": "탄약 {ammo}", "hud.old": "옛날"})
    write(root, "games/forest/content/localization/en.json", {"hud.ammo": "Ammo {ammo}"})
    write(
        root,
        "games/forest/content/ui/hud.ui.json",
        {"entities": [{"name": "ammo", "components": {"Node": {}, "Text": {"key": "hud.ammo"}}}]},
    )


class CheckLocalizationTest(unittest.TestCase):
    def test_tables_that_agree_pass_and_report_what_is_left(self):
        with tempfile.TemporaryDirectory() as root:
            make_repository(root)
            errors, notes = check_localization.check_repository(root)
            self.assertEqual(errors, [])
            self.assertIn("forest: 1 key(s) not translated to 'en' yet: hud.old", notes)
            self.assertIn("forest: 1 key(s) nothing names: hud.old", notes)
            self.assertFalse(any(note.startswith("engine:") for note in notes))

    def test_a_screen_key_the_default_language_lacks_is_an_error(self):
        with tempfile.TemporaryDirectory() as root:
            make_repository(root)
            write(
                root,
                "games/forest/content/ui/pause.ui.json",
                {"entities": [{"name": "title", "components": {"Text": {"key": "pause.title"}}}]},
            )
            errors, _ = check_localization.check_repository(root)
            self.assertEqual(len(errors), 1)
            self.assertIn("entity 'title' shows key 'pause.title'", errors[0])

    def test_a_key_only_another_language_has_is_an_error(self):
        with tempfile.TemporaryDirectory() as root:
            make_repository(root)
            write(root, "games/forest/content/localization/en.json", {"hud.ammo": "Ammo", "hud.amo": "typo"})
            errors, _ = check_localization.check_repository(root)
            self.assertEqual(
                errors, ["forest: 'hud.amo' is in localization/en.json but not in the default language 'ko'"]
            )

    def test_the_editor_has_its_own_table(self):
        with tempfile.TemporaryDirectory() as root:
            make_repository(root)
            write(root, "content/editor/localization/ko.json", {"editor.save": "저장", "editor.old": "옛날"})
            write(root, "tools/editor/src/Shell.cpp", 'const char* Key = "editor.save";\n')
            write(
                root,
                "content/editor/ui/shell.ui.json",
                {"entities": [{"name": "open", "components": {"Text": {"key": "editor.open"}}}]},
            )
            errors, notes = check_localization.check_repository(root)
            self.assertEqual(len(errors), 1)
            self.assertIn("shell.ui.json", errors[0])
            self.assertIn("entity 'open' shows key 'editor.open'", errors[0])
            self.assertIn("editor: 1 key(s) nothing names: editor.old", notes)

    def test_every_editor_string_is_in_every_language(self):
        with tempfile.TemporaryDirectory() as root:
            make_repository(root)
            write(root, "content/editor/localization/ko.json", {"editor.tip.save": "저장", "editor.tip.undo": "취소"})
            write(root, "content/editor/localization/en.json", {"editor.tip.save": "Save"})
            write(
                root,
                "tools/editor/src/Shell.cpp",
                '"editor.tip.save"; "editor.tip.undo"; "editor.tip.redo"; "editor.save";\n',
            )
            errors, _ = check_localization.check_repository(root)
            self.assertEqual(
                errors,
                [
                    "editor: 'editor.tip.undo' has no string in localization/en.json",
                    f"{os.path.join('tools', 'editor', 'src', 'Shell.cpp')}: 'editor.tip.redo' has no string",
                ],
            )

    def test_the_game_default_language_comes_from_its_project(self):
        with tempfile.TemporaryDirectory() as root:
            make_repository(root, game_language="en")
            errors, _ = check_localization.check_repository(root)
            self.assertIn("forest: 'hud.old' is in localization/ko.json but not in the default language 'en'", errors)

    def test_broken_tables_are_errors(self):
        with tempfile.TemporaryDirectory() as root:
            make_repository(root)
            write(root, "games/forest/content/localization/ja.json", "{")
            write(root, "games/forest/content/localization/de.json", {"hud.ammo": 3})
            write(root, "content/localization/README.txt", "not a table")
            errors, _ = check_localization.check_repository(root)
            self.assertEqual(len(errors), 2)
            self.assertTrue(any("ja.json" in error for error in errors))
            self.assertTrue(any("one object of keys and strings" in error for error in errors))

    def test_tables_without_the_default_language_are_an_error(self):
        with tempfile.TemporaryDirectory() as root:
            make_repository(root)
            os.remove(os.path.join(root, "content", "localization", "engine_ko.json"))
            os.remove(os.path.join(root, "games", "forest", "content", "localization", "ko.json"))
            errors, _ = check_localization.check_repository(root)
            self.assertIn("engine: no string table in the default language 'ko' (localization/engine_ko.json)", errors)

    def test_engine_language_comes_from_the_header(self):
        with tempfile.TemporaryDirectory() as root:
            write(root, "UiWorld.h", "nothing here\n")
            with self.assertRaises(SystemExit):
                check_localization.read_engine_language(os.path.join(root, "UiWorld.h"))
        self.assertEqual(check_localization.read_engine_language(), "ko")

    def test_the_repository_passes(self):
        errors, _ = check_localization.check_repository()
        self.assertEqual(errors, [])
        self.assertEqual(check_localization.main(["--quiet"]), 0)


if __name__ == "__main__":
    unittest.main()
