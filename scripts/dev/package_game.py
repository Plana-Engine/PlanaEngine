#!/usr/bin/env python3
"""Makes the package of a game: one folder with its shipping executable and a Data folder, to copy to any PC.

    python3 -B scripts/dev/package_game.py horror_sample --output ../package   # makes ../package/horror_sample
    python3 -B scripts/dev/package_game.py --all --output ../package           # one folder for each games/<name>

Builds what a package is made of from the sources as they are now, in this order: the game and the cooker (the
shipping preset), the `plana` that compiles the shaders (the release preset), the shaders, the package. A build folder
that is not configured yet is configured first. The output must be outside the checkout: a game started inside it also
reads the checkout's content, so a file missing from the package would not show.
"""

import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path
from typing import NamedTuple

REPO_ROOT = Path(__file__).resolve().parents[2]
WINDOWS = sys.platform == "win32"
PLATFORM = "windows" if WINDOWS else "headless"
SHIPPING_PRESET = f"{PLATFORM}-shipping"
SHADER_PRESET = f"{PLATFORM}-release"


class Game(NamedTuple):
    executable: str
    source: Path


def find_games(games_root: Path) -> dict[str, Game]:
    """Returns every games/<name>/plana_project.json by game name."""
    games = {}
    for descriptor in sorted(games_root.glob("*/plana_project.json")):
        project = json.loads(descriptor.read_text(encoding="utf-8"))
        games[project["name"]] = Game(project["executable"], descriptor.parent)
    return games


def output_problem(package: Path, repo_root: Path) -> str:
    """Says why a package cannot be written to this folder; empty when it can."""
    if package.is_relative_to(repo_root):
        return f"{package} is inside the checkout: name an --output outside {repo_root}"
    if package.exists() and (not package.is_dir() or any(package.iterdir())):
        return f"{package} already holds files: delete it or name another --output"
    return ""


def cmake_command(arguments: list[str], windows: bool = WINDOWS) -> list[str]:
    """cmake with these arguments, on Windows in the Visual Studio shell that has the compiler."""
    if not windows:
        return ["cmake", *arguments]
    helpers = REPO_ROOT / "scripts" / "dev" / "build_helpers.ps1"
    quoted = " ".join(f"'{argument}'" for argument in arguments)
    script = f". '{helpers}'; Enter-VsDevShellIfNeeded; cmake {quoted}; exit $LASTEXITCODE"
    return ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", script]


def run(command: list[str]) -> None:
    subprocess.run(command, cwd=REPO_ROOT, check=True)


def build(preset: str, targets: list[str]) -> Path:
    """Builds the targets and returns the folder their executables are in."""
    folder = REPO_ROOT / "build" / preset
    # A configure that failed leaves CMakeCache.txt but no build.ninja.
    if not (folder / "build.ninja").is_file():
        run(cmake_command(["--preset", preset]))
    run(cmake_command(["--build", "--preset", preset, "--target", *targets]))
    return folder / "bin"


def package_games(games: dict[str, Game], output: Path) -> None:
    suffix = ".exe" if WINDOWS else ""
    shipping_bin = build(SHIPPING_PRESET, ["plana_cooker", *(game.executable for game in games.values())])
    shader_bin = build(SHADER_PRESET, ["plana_cli"])
    cooked_shaders = shipping_bin / "shaders" / "cooked"
    cooker = str(shipping_bin / f"plana_cooker{suffix}")
    for name, game in games.items():
        # Neither a shader that no longer exists nor one of another game may stay in the package.
        shutil.rmtree(cooked_shaders, ignore_errors=True)
        content = game.source / "content"
        run(
            [
                str(shader_bin / f"plana{suffix}"),
                "--cook-shaders",
                str(cooked_shaders),
                "--game-content-root",
                str(content),
            ]
        )
        command = [cooker, "--package", name, "--game-source", str(game.source)]
        run([*command, "--input", str(shipping_bin), "--output", str(output / name)])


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
        print(f"packaging stopped: exit code {error.returncode} from {' '.join(error.cmd)}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
