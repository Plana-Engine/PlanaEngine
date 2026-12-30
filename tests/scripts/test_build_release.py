#!/usr/bin/env python3
"""Test for scripts/release/build_release.py: what a release holds and what an update downloads."""

import argparse
import hashlib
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
    "default_language": "ko",
    "default_scene": "game://a.scene.json",
}


def write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def git(root: Path, *arguments: str) -> None:
    identity = ["-c", "user.name=test", "-c", "user.email=test"]
    subprocess.run(["git", *identity, *arguments], cwd=root, check=True, capture_output=True)


class BuildReleaseTest(unittest.TestCase):
    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.root = self.folder / "repo"
        write(self.root / "engine/content/scenes/a.scene.json", "{}")
        write(self.root / "engine/render/shaders/pbr.slang", "shader")
        for name in ["make_model.py", "model_kit/bake.py", "generate_marsh.py"]:
            write(self.root / "scripts/content" / name, "import bpy")
        write(self.root / "samples/showcase/model_recipes/oak_barrel.py", "import model_kit")
        write(self.root / "samples/sample/content/a.scene.json", "{}")
        write(self.root / "samples/sample/sample.plana", json.dumps(GAME))
        for name in build_release.GAMES_FOR_ALL:
            blank = GAME | {"name": name}
            write(self.root / f"samples/{name}/{name}.plana", json.dumps(blank))
            write(self.root / f"samples/{name}/content/a.scene.json", "{}")
        write(self.root / "engine/content/skies/a.png", "image")
        sources = ["models/a.glb", "models/a.png", "materials/a.material.json", "materials/a.slang"]
        for name in sources:
            write(self.root / "samples/sample/content" / name, "source")
        for content, read in [("engine/content", ["skies/a.png"]), ("samples/sample/content", sources)]:
            record = {"sources": {read[0]: dict.fromkeys(read, None)}}
            write(self.root / content / "cooked/cooked_sources.json", json.dumps(record))
        write(self.root / ".gitignore", "cooked/")
        git(self.root, "init")
        git(self.root, "add", ".")
        git(self.root, "commit", "--message", "Released (#1)")
        write(self.root / "engine/content/untracked.txt", "left behind by someone")
        write(self.root / "engine/content/cooked/a.passet", "cooked")
        write(self.root / "samples/sample/content/cooked/b.passet", "cooked")
        for name in [
            "plana.exe",
            "plana_dylib.dll",
            "plana_cooker.exe",
            "plana_player.exe",
            "sample.dll",
            "template_3d.dll",
            "std-1234.dll",
        ]:
            write(self.folder / "bin" / name, name)
        write(self.folder / "bin/build/other.dll", "of the build")
        for name in [*build_release.SLANG_FILES, "slang-llvm.dll"]:
            write(self.folder / "slang/bin" / name, name)
        write(self.folder / "slang/LICENSE", "notice")
        write(self.folder / "licenses.txt", "notices")
        write(self.folder / "runtime/vcruntime140.dll", "runtime")
        for name in ["rust/bin/cargo.exe", "sdk/deps/libplana_core.rmeta", "plana_dylib.dll.lib"]:
            write(self.folder / "code_tools" / name, name)
        for name in ["plana_launcher.exe", "plana_installer.exe"]:
            write(self.folder / "launcher" / name, name)

    def build(self, version: str, previous: Path | None = None, notes: str = "one; two ;") -> dict:
        arguments = argparse.Namespace(
            version=version,
            title="title",
            notes=notes,
            bin=self.folder / "bin",
            launcher=self.folder / "launcher",
            slang=self.folder / "slang",
            licenses=self.folder / "licenses.txt",
            runtime=self.folder / "runtime",
            code_tools=self.folder / "code_tools",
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
                "program": [
                    "licenses/libraries.txt",
                    "plana.exe",
                    "plana_cooker.exe",
                    "plana_dylib.dll",
                    "plana_player.exe",
                    "shaders/pbr.slang",
                    "template_3d.dll",
                ],
                "libraries": [
                    "licenses/slang.txt",
                    *sorted(f"slang/bin/{name}" for name in build_release.SLANG_FILES),
                    "std-1234.dll",
                    "vcruntime140.dll",
                ],
                "model_maker": [
                    "model_maker/make_model.py",
                    "model_maker/model_kit/bake.py",
                    "model_maker/model_recipes/oak_barrel.py",
                ],
                "rust": ["rust/bin/cargo.exe"],
                "sdk": ["plana_dylib.dll.lib", "sdk/deps/libplana_core.rmeta"],
                "content": ["content/scenes/a.scene.json"],
                "cooked": ["content/cooked/a.passet"],
                "sample_program": ["sample.dll"],
                "sample": [
                    "samples/sample/content/a.scene.json",
                    "samples/sample/content/cooked/b.passet",
                    "samples/sample/content/materials/a.material.json",
                    "samples/sample/content/materials/a.slang",
                    "samples/sample/sample.plana",
                ],
                "template_3d": ["samples/template_3d/content/a.scene.json", "samples/template_3d/template_3d.plana"],
            },
        )
        self.assertEqual(
            {product["name"]: product["packs"] for product in manifest["products"]},
            {
                "editor": [],
                "code_tools": ["rust", "sdk"],
                "sample": ["sample_program", "sample"],
                "template_3d": [],
            },
        )
        [sample] = [product for product in manifest["products"] if product["name"] == "sample"]
        self.assertEqual((sample["executable"], sample["game"]), ("plana.exe", "sample"))
        self.assertEqual(manifest["launcher"]["file_name"], "PlanaLauncher.exe")
        self.assertEqual(manifest["installer"]["file_name"], "PlanaEngineSetup.exe")
        self.assertEqual(manifest["notes"], ["one", "two"])
        with tarfile.open(self.folder / "1/sample.tar.gz") as archive:
            self.assertEqual(archive.getnames(), paths["sample"])

    def test_every_level_is_a_product(self) -> None:
        game = GAME | {"name": "showcase", "display_name": "Showcase"}
        texts = {"level.ui": "UI", "level.ui.note": "Screens", "level.toon": "Toon", "level.toon.note": "Anime"}
        write(self.root / "samples/showcase/content/localization/ko.json", json.dumps(texts))
        found = build_release.game_products(self.root, game, ["toon", "ui"])
        products = {product["name"]: product for product in found}
        self.assertEqual(list(products), ["showcase_toon", "showcase_ui"])
        toon = products["showcase_toon"]
        self.assertEqual((toon["display_name"], toon["description"]), ("Toon Showcase", "Anime"))
        self.assertEqual(toon["default_scene"], "game://scenes/toon.scene.json")
        self.assertEqual(toon["packs"], ["showcase_program", "showcase", "showcase_toon"])

    def test_a_level_brings_only_its_own_files_and_the_shared_ones(self) -> None:
        game = GAME | {"name": "showcase"}
        folder = "samples/showcase/content"
        own = {level: [f"scenes/{level}.scene.json", f"cooked/{level}.passet"] for level in ["ui", "toon"]}
        write(self.root / "samples/showcase/showcase.plana", json.dumps(game))
        texts = {f"level.{level}{ending}": level for level in own for ending in ["", ".note"]}
        write(self.root / folder / "localization/ko.json", json.dumps(texts))
        for path in [name for names in own.values() for name in names]:
            write(self.root / folder / path, "{}")
        subprocess.run(["git", "add", folder], cwd=self.root, check=True)
        write(self.folder / "bin/showcase.dll", "program")
        own["ui"].append("scenes/untracked.json")
        with mock.patch.object(build_release, "list_level_files", return_value=own):
            manifest = self.build("1")
        packs = {pack["name"]: [file["path"] for file in pack["files"]] for pack in manifest["packs"]}
        self.assertEqual(packs["showcase"], [f"{folder}/localization/ko.json", "samples/showcase/showcase.plana"])
        for level in own:
            self.assertEqual(
                packs[f"showcase_{level}"], [f"{folder}/cooked/{level}.passet", f"{folder}/scenes/{level}.scene.json"]
            )

    def test_unchanged_pack_points_to_the_release_that_has_it(self) -> None:
        self.build("1")
        write(self.root / "engine/content/scenes/a.scene.json", '{"changed": 1}')
        manifest = self.build("2", self.folder / "1/manifest.json")
        tags = {pack["name"]: pack["archive"]["release_tag"] for pack in manifest["packs"]}
        self.assertEqual({name for name, tag in tags.items() if tag == "v2"}, {"content"})
        self.assertTrue((self.folder / "2/content.tar.gz").exists())
        self.assertFalse((self.folder / "2/program.tar.gz").exists())

    def change(self, **texts: str) -> None:
        for name, text in texts.items():
            write(self.root / f"engine/content/{name}.json", text)
        git(self.root, "add", *(f"engine/content/{name}.json" for name in texts))

    def build_content(self, version: str, previous: str | None = None) -> tuple[dict, dict[str, str]]:
        """The pack `content`, and which release's archive has each of its files."""
        manifest = self.build(version, self.folder / previous / "manifest.json" if previous else None)
        [pack] = [pack for pack in manifest["packs"] if pack["name"] == "content"]
        archives = build_release.archives_of(pack)
        places = {}
        for file in pack["files"]:
            archive = archives[file.get("earlier_archive", len(archives) - 1)]
            places[Path(file["path"]).stem] = archive["release_tag"]
            with tarfile.open(self.folder / archive["release_tag"][1:] / archive["file_name"]) as tar:
                packed = tar.extractfile(file["path"]).read()
            self.assertEqual(hashlib.sha256(packed).hexdigest(), file["sha256"])
        return pack, places

    def test_an_update_has_only_the_files_that_changed(self) -> None:
        self.change(big="b" * 100, middle="m" * 20, small="s" * 5)
        first, _ = self.build_content("1")
        self.assertNotIn("earlier_archives", first)

        self.change(middle="n" * 20)
        second, places = self.build_content("2", "1")
        self.assertEqual(places, {"a.scene": "v1", "big": "v1", "middle": "v2", "small": "v1"})
        self.assertEqual(second["earlier_archives"], [first["archive"]])
        with tarfile.open(self.folder / "2/content.tar.gz") as archive:
            self.assertEqual(archive.getnames(), ["content/middle.json"])

        self.change(small="t" * 5)
        _, places = self.build_content("3", "2")
        self.assertEqual(places, {"a.scene": "v1", "big": "v1", "middle": "v2", "small": "v3"})

        # As large as what is still used of both archives before it, but not of the first.
        self.change(new="n" * 25)
        fourth, places = self.build_content("4", "3")
        self.assertEqual(places, {"a.scene": "v1", "big": "v1", "middle": "v4", "small": "v4", "new": "v4"})
        self.assertEqual(fourth["earlier_archives"], [first["archive"]])

        self.change(big="c" * 100)
        fifth, _ = self.build_content("5", "4")
        self.assertNotIn("earlier_archives", fifth)

    def test_a_removed_file_needs_no_new_archive(self) -> None:
        self.change(big="b" * 100)
        first, _ = self.build_content("1")
        git(self.root, "rm", "--cached", "engine/content/big.json")
        second, places = self.build_content("2", "1")
        self.assertEqual(places, {"a.scene": "v1"})
        self.assertEqual(second["archive"], first["archive"])
        self.assertFalse((self.folder / "2/content.tar.gz").exists())

    def test_news_are_the_changes_since_the_last_release(self) -> None:
        self.build("1")
        git(self.root, "commit", "--allow-empty", "--message", "문 여는 소리 추가 (#2)")
        git(self.root, "commit", "--allow-empty", "--message", "Keep one copy of the noise (#3)")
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
        write(self.root / "engine/content/local/model.vrm", "may not be redistributed")
        with self.assertRaisesRegex(ValueError, "may not be redistributed"):
            self.build("1")

    def test_missing_program_stops_the_release(self) -> None:
        (self.folder / "bin/plana.exe").unlink()
        with self.assertRaises(FileNotFoundError):
            self.build("1")


if __name__ == "__main__":
    unittest.main()
