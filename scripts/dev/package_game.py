#!/usr/bin/env python3
"""Makes the package of a game: one folder with its program and a Data folder, to copy to any PC.

    python3 -B scripts/dev/package_game.py horror_sample --output ../package   # makes ../package/horror_sample
    python3 -B scripts/dev/package_game.py --all --output ../package           # one folder for each games/<name>

Builds what a package is made of from the sources as they are now: the game as one program without the tools, the
cooked assets with compressed textures, the shaders and the licenses. What did not change since the last package is not
built again. The output must be outside the checkout: a game started inside it also reads the checkout's content, so a
file missing from the package would not show. Needs cargo-about, and the Slang compiler (slangc) on PATH or in the
folder that PLANA_SLANG_DIR names.
"""

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
WINDOWS = sys.platform == "win32"
BUILD = REPO_ROOT / "target" / "packages"


def find_games(games_root: Path) -> dict[str, Path]:
    """The folder of every game by its name."""
    return {project.parent.name: project.parent for project in sorted(games_root.glob("*/plana_project.json"))}


def output_problem(package: Path, repo_root: Path) -> str:
    """Says why a package cannot be written to this folder; empty when it can."""
    if package.is_relative_to(repo_root):
        return f"{package} is inside the checkout: name an --output outside {repo_root}"
    if package.exists() and (not package.is_dir() or any(package.iterdir())):
        return f"{package} already holds files: delete it or name another --output"
    return ""


def run(command: list[str | Path], environment: dict[str, str] | None = None) -> None:
    subprocess.run(command, cwd=REPO_ROOT, check=True, env=os.environ | (environment or {}))


def shipping_environment() -> dict[str, str]:
    """One file that needs no library beside it, instead of the shared libraries that .cargo/config.toml asks for."""
    flags = ["-Cprefer-dynamic=no", *(["-Ctarget-feature=+crt-static"] if WINDOWS else [])]
    return {"CARGO_ENCODED_RUSTFLAGS": "\x1f".join(flags)}


def build_programs(games: list[str]) -> None:
    packages = [argument for game in games for argument in ["-p", game]]
    features = ",".join(f"{game}/shipping" for game in games)
    command = ["cargo", "build", "--locked", "--profile", "shipping", "--bins", *packages, "--features", features]
    # A folder of its own: other flags build every crate anew.
    run([*command, "--target-dir", BUILD.parent / "player"], shipping_environment())
    for game in games:
        name = f"plana_{game}{'.exe' if WINDOWS else ''}"
        shutil.copy2(BUILD.parent / "player" / "shipping" / name, BUILD / name)


def build_tools() -> None:
    """All that `cargo build` makes: a build of single packages has other features and builds every crate anew."""
    run(["cargo", "build", "--locked", "--release"])


def tool(name: str) -> Path:
    return REPO_ROOT / "target" / "release" / f"{name}{'.exe' if WINDOWS else ''}"


def copy_shader_files() -> None:
    """The tables that shaders read, and their licenses."""
    source = REPO_ROOT / "engine" / "render" / "shaders"
    (BUILD / "shaders").mkdir(exist_ok=True)
    for file in [*source.glob("*.dds"), source / "LICENSE.txt"]:
        shutil.copy2(file, BUILD / "shaders" / file.name)


def cook_shaders(game: Path) -> None:
    cooked = BUILD / "shaders" / "cooked"
    # Neither a shader that no longer exists nor one of another game may stay in the package.
    shutil.rmtree(cooked, ignore_errors=True)
    run([tool("plana"), "--cook-shaders", cooked, "--game-content-root", game / "content"])


def write_licenses(game: Path) -> None:
    """Of every library in the program, for the package's ThirdPartyNotices.txt."""
    command = ["cargo", "about", "generate", REPO_ROOT / "scripts" / "dev" / "licenses.hbs", "--fail", "--locked"]
    (BUILD / "licenses").mkdir(exist_ok=True)
    where = ["--manifest-path", game / "Cargo.toml", "--features", "shipping", "--config", REPO_ROOT / "about.toml"]
    run([*command, *where, "--output-file", BUILD / "licenses" / "Libraries.txt"])


def package_games(games: dict[str, Path], output: Path) -> None:
    if not shutil.which("cargo-about"):
        raise FileNotFoundError(
            "cargo-about, which lists the licenses, is missing: cargo install --locked --features cli cargo-about"
        )
    BUILD.mkdir(parents=True, exist_ok=True)
    build_programs(list(games))
    build_tools()
    copy_shader_files()
    contents = [REPO_ROOT / "engine/content", *(game / "content" for game in games.values())]
    for content in contents:
        cooked = BUILD / content.relative_to(REPO_ROOT / "engine" if content == contents[0] else REPO_ROOT) / "cooked"
        run([tool("plana_cooker"), "--content", content, "--output", cooked, "--compress-textures"])
    for name, game in games.items():
        cook_shaders(game)
        write_licenses(game)
        contents = ["--engine-content", REPO_ROOT / "engine/content"]
        run([tool("plana_cooker"), "--package", game, *contents, "--input", BUILD, "--output", output / name])
        # Everything that its content names is there.
        run([output / name / f"plana_{name}{'.exe' if WINDOWS else ''}", "--content-check"])


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter, allow_abbrev=False
    )
    chosen = parser.add_mutually_exclusive_group(required=True)
    chosen.add_argument("game", nargs="?", help="folder name in games/")
    chosen.add_argument("--all", action="store_true", help="package every game")
    parser.add_argument("--output", required=True, type=Path, help="folder that gets one new folder per game")
    args = parser.parse_args()
    games = find_games(REPO_ROOT / "games")
    if not args.all:
        if args.game not in games:
            print(f"no game '{args.game}' in games/: {', '.join(games)}", file=sys.stderr)
            return 1
        games = {args.game: games[args.game]}
    output = args.output.resolve()
    for name in games:
        if problem := output_problem(output / name, REPO_ROOT):
            print(problem, file=sys.stderr)
            return 1
    try:
        package_games(games, output)
    except subprocess.CalledProcessError as error:
        print(f"packaging stopped: exit code {error.returncode} from {' '.join(map(str, error.cmd))}", file=sys.stderr)
        return 1
    except FileNotFoundError as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
