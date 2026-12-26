#!/usr/bin/env python3
"""Runs each product of a release as somebody who chose only that one gets it: with its own packs and those for all.

    python -B scripts/release/check_release.py --release ../release --repository https://github.com/<owner>/<name>
    python -B scripts/release/check_release.py --bin build/headless-debug/bin  # Linux

--release checks what build_release.py wrote, before it goes out (.github/workflows/release.yml). --bin checks the same
products and packs of a finished build without writing them, and the package of every game: CTest
`plana_release_check`, so that the merge queue refuses a change that would break either.
A game's file check (--check-content) reads all its files; two frames show that its scene starts.
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
from collections.abc import Callable
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(SCRIPTS / "release"), str(SCRIPTS / "dev")]
import build_release  # noqa: E402
import package_game  # noqa: E402

Unpack = Callable[[str, Path], list[str]]  # Puts a pack's files into the engine folder and names them.


def run(command: list[str | Path], folder: Path) -> None:
    """Fails also on a logged error: a missing prefab or scene file does not end the game."""
    result = subprocess.run(
        command, cwd=folder, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding="utf-8", errors="replace"
    )
    if result.returncode or "[ERROR]" in result.stdout:
        words = " ".join(map(str, command))
        raise ValueError(f"{words} failed with exit code {result.returncode}:\n{result.stdout}")


def check_products(products: list[dict], packs: list[str], unpack: Unpack, engine: Path) -> None:
    chosen = {pack for product in products for pack in product["packs"]}
    for pack in packs:
        if pack not in chosen:
            unpack(pack, engine)
    for product in products:
        files = [file for pack in product["packs"] for file in unpack(pack, engine)]
        program = engine / product["executable"]
        run([program, "--check-content"], engine)
        run([program, "--scene", product["default_scene"], "--frames", "2"], engine)
        for file in files:
            (engine / file).unlink()
        print(f"{product['name']} runs")


def link(source: Path, target: Path) -> None:
    target.parent.mkdir(parents=True, exist_ok=True)
    os.link(source, target)


def check_release(release: Path, repository: str, engine: Path) -> None:
    manifest = json.loads((release / "manifest.json").read_text(encoding="utf-8"))
    packs = {pack["name"]: pack for pack in manifest["packs"]}

    def unpack(name: str, folder: Path) -> list[str]:
        archive = packs[name]["archive"]
        file = release / archive["file_name"]
        if not file.exists():  # unchanged since an earlier release
            file = engine.parent / archive["file_name"]
            if not file.exists():
                url = f"{repository}/releases/download/{archive['release_tag']}/{archive['file_name']}"
                urllib.request.urlretrieve(url, file)
        with tarfile.open(file) as tar:
            tar.extractall(folder)
        return [entry["path"] for entry in packs[name]["files"]]

    check_products(manifest["products"], list(packs), unpack, engine)


def check_build(root: Path, bin_folder: Path, work: Path) -> None:
    programs = work / "bin"  # the build's files, with the programs named as in a release
    for file in [*bin_folder.glob("*.so"), *build_release.files_below(bin_folder / "shaders")]:
        link(file, programs / file.relative_to(bin_folder))
    games = package_game.find_games(root / "games")
    for name in ["plana", "plana_cooker", *(game.executable for game in games.values())]:
        link(bin_folder / name, programs / f"{name}.exe")
    products, packs = build_release.collect_products_and_packs(
        root, programs, work / "no_libraries", work / "no_runtime"
    )

    def unpack(name: str, folder: Path) -> list[str]:
        for path, source in packs[name].items():
            link(source, folder / path)
        return list(packs[name])

    for library in programs.glob("*.so"):  # a debug game's code, which no pack names
        link(library, work / "engine" / library.name)
    check_products(products, list(packs), unpack, work / "engine")
    for name, game in games.items():
        check_game_package(root, name, game, programs, work / "package")


def check_game_package(root: Path, name: str, game: package_game.Game, programs: Path, work: Path) -> None:
    """package_game.py's last step on this build, with stand-ins for the shaders and licenses only a shipping build has.

    A shipping build also cooks nothing of the Editor.
    """
    executable = f"{game.executable}.exe"
    shipping = work / "bin"
    for path, text in {
        executable: "",  # the real one is linked into the package, a copy of a debug build takes long
        "projects.json": json.dumps({"projects": [{"name": name, "executable": executable}]}),
        "licenses/library.txt": "A license.",
        "shaders/cooked/shader.spv": "A shader.",
    }.items():
        (shipping / path).parent.mkdir(parents=True, exist_ok=True)
        (shipping / path).write_text(text, encoding="utf-8")
    for folder, target in {root / "content": "content", game.source / "content": f"games/{name}/content"}.items():
        for file in build_release.content_files(root, folder):
            link(file, shipping / target / file.relative_to(folder))
    manifest = shipping / "content/cooked/asset_manifest.json"
    cooked = json.loads(manifest.read_text(encoding="utf-8"))
    for section in ["assets", "models"]:
        cooked[section] = {
            name: entry for name, entry in cooked[section].items() if not name.startswith("engine://editor/")
        }
    manifest.unlink()  # a link to the build's own
    manifest.write_text(json.dumps(cooked), encoding="utf-8")
    command = [programs / "plana_cooker.exe", "--package", name, "--game-source", game.source]
    run([*command, "--input", shipping, "--output", work / "game"], work)
    (work / "game" / executable).unlink()
    for file in [programs / executable, *programs.glob("*.so")]:
        link(file, work / "game" / file.name)
    run([work / "game" / executable, "--check-content"], work)
    shutil.rmtree(work)
    print(f"the package of {name} is complete")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    checked = parser.add_mutually_exclusive_group(required=True)
    checked.add_argument("--release", type=Path, help="folder that build_release.py wrote")
    checked.add_argument("--bin", type=Path, help="bin folder of a Linux build")
    parser.add_argument("--repository", default="", help="with --release: where the packs of earlier releases are")
    arguments = parser.parse_args()
    # Beside what is checked, for hard links; so deep that no game finds the content of the checkout above it.
    place = (arguments.release or arguments.bin).resolve().parent / "release_check" / "programs"
    place.mkdir(parents=True, exist_ok=True)
    try:
        with tempfile.TemporaryDirectory(dir=place) as work:
            if arguments.release:
                check_release(arguments.release, arguments.repository, Path(work) / "engine")
            else:
                check_build(build_release.REPO_ROOT, arguments.bin.resolve(), Path(work))
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"check_release: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
