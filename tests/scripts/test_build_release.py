#!/usr/bin/env python3
"""Test for scripts/release/build_release.py: what a release holds and what an update downloads."""

import argparse
import json
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts" / "release"))
import build_release  # noqa: E402

GAME = {
    "name": "sample",
    "display_name": "Sample",
    "description": "",
    "executable": "plana_sample",
    "default_language": "ko",
    "default_scene": "game://a.scene.json",
}


def write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


class BuildReleaseTest(unittest.TestCase):
    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.root = self.folder / "repo"
        write(self.root / "content/scenes/a.scene.json", "{}")
        write(self.root / "scripts/content/make_model.py", "import bpy")
        write(self.root / "games/sample/content/a.scene.json", "{}")
        write(self.root / "games/sample/plana_project.json", json.dumps(GAME))
        for name in build_release.GAMES_FOR_ALL:
            blank = GAME | {"name": name, "executable": "plana_blank"}
            write(self.root / f"games/{name}/plana_project.json", json.dumps(blank))
            write(self.root / f"games/{name}/content/a.scene.json", "{}")
        for name in build_release.UNRELEASED_GAMES:
            write(self.root / f"games/{name}/plana_project.json", json.dumps(GAME | {"name": name}))
            write(self.root / f"games/{name}/content/a.scene.json", "{}")
        subprocess.run(["git", "init", "--quiet"], cwd=self.root, check=True)
        subprocess.run(["git", "add", "."], cwd=self.root, check=True)
        write(self.root / "content/untracked.txt", "left behind by someone")
        write(self.root / "content/cooked/a.passet", "cooked")
        write(self.root / "games/sample/content/cooked/b.passet", "cooked")
        for name in [
            "plana.exe",
            "plana_cooker.exe",
            "plana_sample.exe",
            "plana_blank.exe",
            "plana_tests.exe",
            "slang.dll",
        ]:
            write(self.folder / "bin" / name, name)
        write(self.folder / "bin/shaders/pbr.slang", "shader")
        write(self.folder / "libraries/share/yoga/copyright", "notice")
        write(self.folder / "runtime/vcruntime140.dll", "runtime")
        write(self.folder / "launcher.exe", "launcher")

    def build(self, version: str, previous: Path | None = None, notes: str = "one; two ;") -> dict:
        arguments = argparse.Namespace(
            version=version,
            title="title",
            notes=notes,
            bin=self.folder / "bin",
            launcher=self.folder / "launcher.exe",
            libraries=self.folder / "libraries",
            runtime=self.folder / "runtime",
            previous=previous,
            output=self.folder / version,
        )
        return build_release.build_release(arguments, self.root)

    def test_release_holds_only_what_a_user_needs(self) -> None:
        manifest = self.build("1")
        paths = {pack["name"]: [file["path"] for file in pack["files"]] for pack in manifest["packs"]}
        self.assertEqual(
            paths,
            {
                "program": ["plana.exe", "plana_blank.exe", "plana_cooker.exe", "shaders/pbr.slang"],
                "libraries": ["licenses/third_party/yoga.txt", "slang.dll", "vcruntime140.dll"],
                "content": ["content/scenes/a.scene.json"],
                "cooked": ["content/cooked/a.passet"],
                "sample_program": ["plana_sample.exe"],
                "sample": ["games/sample/content/a.scene.json", "games/sample/content/cooked/b.passet"],
                "template_3d": ["games/template_3d/content/a.scene.json"],
            },
        )
        self.assertEqual(
            {product["name"]: product["packs"] for product in manifest["products"]},
            {"editor": [], "sample": ["sample_program", "sample"], "template_3d": []},
        )
        self.assertEqual(manifest["notes"], ["one", "two"])
        with tarfile.open(self.folder / "1/sample.tar.gz") as archive:
            self.assertEqual(archive.getnames(), paths["sample"])

    def test_every_scene_of_a_game_with_levels_is_a_product(self) -> None:
        game = GAME | {"name": "showcase", "display_name": "Showcase", "executable": "plana_showcase"}
        texts = {"level.ui": "UI", "level.ui.note": "Screens", "level.toon": "Toon", "level.toon.note": "Anime"}
        content = self.root / "games/showcase/content"
        for level in ["ui", "toon"]:
            write(content / f"scenes/{level}.scene.json", "{}")
        write(content / "localization/ko.json", json.dumps(texts))
        products = {product["name"]: product for product in build_release.game_products(self.root, game)}
        self.assertEqual(list(products), ["showcase_toon", "showcase_ui"])
        toon = products["showcase_toon"]
        self.assertEqual((toon["display_name"], toon["description"]), ("Toon Showcase", "Anime"))
        self.assertEqual(toon["default_scene"], "game://scenes/toon.scene.json")
        self.assertEqual(toon["packs"], ["showcase_program", "showcase", "showcase_toon"])

    def test_a_level_brings_only_its_own_files_and_the_shared_ones(self) -> None:
        game = GAME | {"name": "showcase", "executable": "plana_showcase"}
        folder = "games/showcase/content"
        own = {level: [f"scenes/{level}.scene.json", f"cooked/{level}.passet"] for level in ["ui", "toon"]}
        write(self.root / "games/showcase/plana_project.json", json.dumps(game))
        texts = {f"level.{level}{ending}": level for level in own for ending in ["", ".note"]}
        write(self.root / folder / "localization/ko.json", json.dumps(texts))
        for path in [name for names in own.values() for name in names]:
            write(self.root / folder / path, "{}")
        subprocess.run(["git", "add", folder], cwd=self.root, check=True)
        write(self.folder / "bin/plana_showcase.exe", "program")
        own["ui"].append("scenes/untracked.json")
        with mock.patch.object(build_release, "list_level_files", return_value=own):
            manifest = self.build("1")
        packs = {pack["name"]: [file["path"] for file in pack["files"]] for pack in manifest["packs"]}
        self.assertEqual(packs["showcase"], [f"{folder}/localization/ko.json"])
        for level in own:
            self.assertEqual(
                packs[f"showcase_{level}"], [f"{folder}/cooked/{level}.passet", f"{folder}/scenes/{level}.scene.json"]
            )

    def test_every_level_of_this_repository_has_its_texts(self) -> None:
        root = Path(__file__).resolve().parents[2]
        for game in build_release.read_released_games(root):
            for product in build_release.game_products(root, game):
                self.assertTrue(product["display_name"], product["name"])

    def test_unchanged_pack_points_to_the_release_that_has_it(self) -> None:
        self.build("1")
        write(self.root / "content/scenes/a.scene.json", '{"changed": 1}')
        manifest = self.build("2", self.folder / "1/manifest.json")
        tags = {pack["name"]: pack["archive"]["release_tag"] for pack in manifest["packs"]}
        self.assertEqual({name for name, tag in tags.items() if tag == "v2"}, {"content"})
        self.assertTrue((self.folder / "2/content.tar.gz").exists())
        self.assertFalse((self.folder / "2/program.tar.gz").exists())

    def test_news_are_the_changes_since_the_last_release(self) -> None:
        def git(*arguments: str) -> None:
            identity = ["-c", "user.name=test", "-c", "user.email=test"]
            subprocess.run(["git", *identity, *arguments], cwd=self.root, check=True, capture_output=True)

        self.build("1")
        git("commit", "--message", "Released (#1)")
        git("tag", "v1")
        git("commit", "--allow-empty", "--message", "문 여는 소리 추가 (#2)")
        manifest = self.build("2", self.folder / "1/manifest.json", notes="")
        self.assertEqual(manifest["notes"], ["문 여는 소리 추가"])

    def test_same_files_give_the_same_archive(self) -> None:
        first = self.build("1")
        second = self.build("2")
        self.assertEqual(
            [pack["archive"]["sha256"] for pack in first["packs"]],
            [pack["archive"]["sha256"] for pack in second["packs"]],
        )

    def test_local_only_content_stops_the_release(self) -> None:
        write(self.root / "content/local/model.vrm", "may not be redistributed")
        with self.assertRaisesRegex(ValueError, "may not be redistributed"):
            self.build("1")

    def test_missing_program_stops_the_release(self) -> None:
        (self.folder / "bin/plana.exe").unlink()
        with self.assertRaises(FileNotFoundError):
            self.build("1")


if __name__ == "__main__":
    unittest.main()
