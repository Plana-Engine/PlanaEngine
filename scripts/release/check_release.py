#!/usr/bin/env python3
"""Runs each product of a release as somebody who chose only that one gets it: with its own packs and those for all.

    python -B scripts/release/check_release.py --release ../release --repository https://github.com/<owner>/<name>
    python -B scripts/release/check_release.py --bin target/debug  # Linux

--release checks what build_release.py wrote, before it goes out (.github/workflows/release.yml). --bin checks the same
products and packs of what `cargo build` made without writing them, and the package of every game: CI runs it, so that
no change breaks either.
Both also make a game outside the engine's folder, play it and package it, without code of its own and with,
and run the tests of its code.
A game's file check (--content-check) reads all its files; two frames show that its scene starts.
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

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_release  # noqa: E402
import make_code_tools  # noqa: E402

GAME_TEST = """use my_game::MyGame;
use plana_gameplay::game::Game;

#[test]
fn named() { assert_eq!(MyGame.name(), "my_game"); }
"""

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
        program = [engine / product["executable"], *(["--game", product["game"]] if "game" in product else [])]
        if product["name"] == build_release.CODE_TOOLS_PRODUCT["name"]:
            check_own_game(engine)
        else:
            run([*program, "--content-check"], engine)
            run([*program, "--scene", product["default_scene"], "--frames", "2"], engine)
        for file in files:
            (engine / file).unlink()
        print(f"{product['name']} runs")


def check_own_game(engine: Path) -> None:
    plana = engine / build_release.ENGINE
    game = engine.parent / "my_games" / "my_game"
    run([plana, "--new-game", game, "--display-name", "내 게임"], engine.parent)
    for package in ["package_without_code", "package_with_code"]:
        if package == "package_with_code":
            run([plana, "--game", game, "--add-code"], engine.parent)
            run_tests_of_game(plana, game)
        run([plana, "--game", game, "--content-check"], engine.parent)
        run([plana, "--game", game, "--frames", "2"], engine.parent)
        run([plana, "--game", game, "--package", engine.parent / package], engine.parent)
        [program] = [file for file in (engine.parent / package).iterdir() if file.stem == "plana_my_game"]
        run([program, "--frames", "2"], engine.parent)
        shutil.rmtree(engine.parent / package)
    print("a game of its own is made, played and packaged")


def run_tests_of_game(plana: Path, game: Path) -> None:
    """One that passes and names the game and the engine, and then one that fails."""
    tests = game / "tests" / "all" / "main.rs"
    tests.parent.mkdir(parents=True)
    tests.write_text(GAME_TEST, encoding="utf-8")
    run([plana, "--game", game, "--test"], game.parent)
    tests.write_text(f"{GAME_TEST}#[test]\nfn wrong() {{ assert_eq!(1, 2); }}\n", encoding="utf-8")
    result = subprocess.run([plana, "--game", game, "--test"], cwd=game.parent, capture_output=True, encoding="utf-8")
    if result.returncode == 0 or "wrong ... FAILED" not in result.stdout:
        raise ValueError(f"a wrong test of a game is not reported:\n{result.stdout}{result.stderr}")
    shutil.rmtree(tests.parents[1])


def check_game_beside_checkout(plana: Path) -> None:
    """The engine of a checkout compiles it against what cargo made, without code tools."""
    with tempfile.TemporaryDirectory() as folder:
        game = Path(folder) / "my_game"
        run([plana, "--new-game", game], game.parent)
        run([plana, "--game", game, "--add-code"], game.parent)
        run([plana, "--game", game, "--frames", "2"], game.parent)
        run_tests_of_game(plana, game)
    print("the engine of the checkout plays and tests a game outside it")


def link(source: Path, target: Path) -> None:
    target.parent.mkdir(parents=True, exist_ok=True)
    os.link(source, target)


def check_release(release: Path, repository: str, engine: Path) -> None:
    manifest = json.loads((release / "manifest.json").read_text(encoding="utf-8"))
    packs = {pack["name"]: pack for pack in manifest["packs"]}

    def unpack(name: str, folder: Path) -> list[str]:
        archives = build_release.archives_of(packs[name])
        for index, archive in enumerate(archives):
            file = release / archive["file_name"]
            if archive["release_tag"] != f"v{manifest['version']}":
                file = engine.parent / f"{archive['release_tag']}_{archive['file_name']}"
                if not file.exists():
                    url = f"{repository}/releases/download/{archive['release_tag']}/{archive['file_name']}"
                    urllib.request.urlretrieve(url, file)
            with tarfile.open(file) as tar:
                for entry in packs[name]["files"]:
                    if entry.get("earlier_archive", len(archives) - 1) == index:
                        tar.extract(entry["path"], folder)
        return [entry["path"] for entry in packs[name]["files"]]

    check_products(manifest["products"], list(packs), unpack, engine)


def check_build(root: Path, bin_folder: Path, work: Path) -> None:
    programs = work / "bin"  # the build's files, with the names that they have in a release
    programs.mkdir()
    libraries = list(bin_folder.glob("*.so"))
    for library in libraries:
        link(library, programs / library.with_suffix(".dll").name.removeprefix("lib"))
        link(library, programs / library.name)  # for the cooker, which runs there
    for name in ["plana", "plana_cooker", "plana_player"]:
        link(bin_folder / name, programs / f"{name}.exe")
    games = {project.parent.name: project.parent for project in sorted(root.glob("samples/*/plana_project.json"))}
    for content in [root / "engine/content", *(game / "content" for game in games.values())]:
        run([bin_folder / "plana_cooker", "--content", content], root)
    slang = work / "slang"
    for file in [slang / "LICENSE", *(slang / "bin" / name for name in build_release.SLANG_FILES)]:
        write_stand_in(file)
    licenses = write_stand_in(work / "licenses.txt")
    code_tools = work / "code_tools"
    make_code_tools.make_code_tools(code_tools, "dev" if bin_folder.name == "debug" else bin_folder.name, None)
    products, packs = build_release.collect_products_and_packs(
        root, programs, slang, work / "no_runtime", licenses, code_tools
    )

    def unpack(name: str, folder: Path) -> list[str]:
        for path, source in packs[name].items():
            link(source, folder / path)
        return list(packs[name])

    # Under the names that this system looks for, which no pack has.
    for file in [*libraries, *(bin_folder / name for name in ["plana", "plana_cooker", "plana_player"])]:
        link(file, work / "engine" / file.name)
    check_products(products, list(packs), unpack, work / "engine")
    check_game_beside_checkout(bin_folder / "plana")
    for name, game in games.items():
        check_game_package(root, name, game, bin_folder / "plana_cooker", work / "package")


def write_stand_in(file: Path) -> Path:
    file.parent.mkdir(parents=True, exist_ok=True)
    file.write_text(f"Stands in for {file.name}.", encoding="utf-8")
    return file


def check_game_package(root: Path, name: str, game: Path, cooker: Path, work: Path) -> None:
    """The last step of `plana --package` on the content of this build, which finds everything that the game uses.

    What only the build for players has is a stand-in: the program, the shaders and the licenses.
    """
    build = work / "build"
    for file in [f"plana_{name}", "licenses/Libraries.txt", "shaders/cooked/shader.spv"]:
        write_stand_in(build / file)
    for source, cooked in [
        ("engine/content/cooked", "content/cooked"),
        (f"samples/{name}/content/cooked", f"samples/{name}/content/cooked"),
    ]:
        for file in build_release.files_below(root / source):
            link(file, build / cooked / file.relative_to(root / source))
    contents = ["--engine-content", root / "engine/content"]
    run([cooker, "--package", game, *contents, "--input", build, "--output", work / "game"], work)
    shutil.rmtree(work)
    print(f"the package of {name} is complete")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    checked = parser.add_mutually_exclusive_group(required=True)
    checked.add_argument("--release", type=Path, help="folder that build_release.py wrote")
    checked.add_argument("--bin", type=Path, help="folder of the programs that cargo built on Linux")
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
