#!/usr/bin/env python3
"""Makes the package of a game outside the checkout with nothing but an installed engine: no compiler, no checkout.

    python3 -B trials/outside_game/package_outside.py --engine <engine folder> --game <game folder> --output <new folder>

The game's code, when it has some, was built before (`plana --project <game> --build`).
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

WINDOWS = sys.platform == "win32"
EXE = ".exe" if WINDOWS else ""


def library(name: str) -> str:
    return f"{name}.dll" if WINDOWS else f"lib{name}.so"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--engine", type=Path, required=True)
    parser.add_argument("--game", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    options = parser.parse_args()
    engine, game, output = options.engine.resolve(), options.game.resolve(), options.output.resolve()
    start = time.time()
    project = json.loads((game / "plana_project.json").read_text(encoding="utf-8"))
    name = project["Name"]
    environment = os.environ | {"PLANA_SLANG_DIR": str(engine / "slang")}
    work = Path(tempfile.mkdtemp())
    build = work / "build"

    def run(*command: str | Path) -> None:
        subprocess.run(command, cwd=work, env=environment, check=True, stdout=subprocess.DEVNULL)

    # The packager wants the folders as they lie in a checkout.
    shutil.copytree(engine / "content", work / "content", copy_function=os.link if not WINDOWS else shutil.copy2)
    shutil.copytree(game, work / "games" / name, ignore=shutil.ignore_patterns("target", "cooked"))
    copied = work / "games" / name
    cooker, plana = engine / f"plana_cooker{EXE}", engine / f"plana{EXE}"
    build.mkdir()
    shutil.copy2(engine / f"plana_player{EXE}", build / f"plana_{name}{EXE}")
    (build / "licenses").mkdir()
    (build / "licenses" / "Libraries.txt").write_text("Trial: the engine brings this list.\n", encoding="utf-8")
    run(
        cooker,
        "--content",
        copied / "content",
        "--output",
        build / "games" / name / "content/cooked",
        "--compress-textures",
    )
    run(cooker, "--content", work / "content", "--output", build / "content/cooked", "--compress-textures")
    (build / "shaders").mkdir()
    for file in (engine / "shaders").glob("*.dds"):
        shutil.copy2(file, build / "shaders")
    run(plana, "--cook-shaders", build / "shaders/cooked", "--game-content-root", copied / "content")
    run(cooker, "--package", copied, "--input", build, "--output", output)
    shutil.copy2(game / "plana_project.json", output / "Data")
    own = game / "target" / "debug" / library(name)
    shutil.copy2(own if (game / "Cargo.toml").exists() else engine / library("template_3d"), output / library(name))
    for file in [engine / library("plana_engine_library"), *engine.glob("std-*.dll"), *engine.glob("libstd-*.so")]:
        shutil.copy2(file, output)
    if WINDOWS:
        for file in engine.glob("vcruntime*.dll"):
            shutil.copy2(file, output)
    shutil.rmtree(work)
    program = output / f"plana_{name}{EXE}"
    beside = os.environ | ({} if WINDOWS else {"LD_LIBRARY_PATH": str(output)})  # Windows looks there by itself.
    checked = subprocess.run([program, "--content-check"], cwd=output, env=beside)
    played = subprocess.run([program, "--frames", "60"], cwd=output, env=beside)
    size = sum(file.stat().st_size for file in output.rglob("*") if file.is_file()) / 1e6
    is_right = checked.returncode == played.returncode == 0
    print(f"{'OK' if is_right else 'FAILED'} package {size:.0f} MB in {time.time() - start:.1f} s: "
          f"{sorted(file.name for file in output.iterdir())}")  # fmt: skip
    sys.exit(0 if is_right else 1)


if __name__ == "__main__":
    main()
