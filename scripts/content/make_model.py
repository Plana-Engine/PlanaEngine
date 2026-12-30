#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# /// script
# requires-python = "==3.13.*"
# dependencies = ["bpy==5.3.1", "pillow==12.1.0", "scipy==1.17.1"]
# ///
"""Makes a prop from its recipe with Blender, without a window: sculpts it, bakes it and writes the .glb of the game.

    uv run --script scripts/content/make_model.py oak_barrel

A recipe is scripts/content/model_recipes/<name>.py: the shape, wear and surface of one model as code, written by an AI
agent and changed until the model looks right. Read model_recipes/oak_barrel.py before writing one, and hand_winch.py
for a machine of many parts. Look at photos of the real thing first and take the sizes of the parts from it: the script
compares them with what the recipe built, and stops before the long bake when a part has another size, floats or reaches
deep into another. The result is
samples/<GAME of the recipe>/content/models/<name>/<name>.glb with the detail textures of its materials, committed with
the recipe. An engine with the game open cooks it and swaps it in by itself; the first time, place it with a prefab.
Look at it with render_turnaround and have new agents, who have not seen the recipe, name its worst flaws beside a photo
of the real thing.

It suits hard props and architecture at a middle distance, not close-ups, characters or plants. A run takes about three
minutes on four cores.

`uv` (`python -m pip install uv`) fetches Python 3.13 and Blender on the first run, about 400 MB, into its own cache and
checks them against make_model.py.lock. The scans go to downloads/model_making/. Only this script needs any of it: the
build, CI and the games read the committed .glb.
"""

import argparse
import importlib
import pathlib
import sys
import time

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
import bpy  # noqa: E402
from cc0_assets import ROOT, download_all  # noqa: E402
from downloads_directory import downloads_directory  # noqa: E402
from model_kit.bake import make_game_mesh, save_baked_model  # noqa: E402
from model_kit.detail import save_details  # noqa: E402
from model_kit.surface import ScanImages  # noqa: E402

RECIPES = pathlib.Path(__file__).with_name("model_recipes")


def main():
    names = sorted(path.stem for path in RECIPES.glob("*.py"))
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("recipe", choices=names)
    name = parser.parse_args().recipe
    started = time.monotonic()
    recipe = importlib.import_module(f"model_recipes.{name}")

    downloads = downloads_directory() / "model_making"
    download_all(recipe.SCANS.values(), downloads)

    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.context.scene.render.engine = "CYCLES"
    bpy.context.scene.cycles.device = "CPU"
    scans = {key: ScanImages(scan, downloads) for key, scan in recipe.SCANS.items()}
    sculpt = recipe.make_sculpt(scans)
    print(f"[make_model] sculpted {len(sculpt.points):,} points")
    game_mesh = make_game_mesh(sculpt, name, recipe.TEXTURE_SIZE)
    graph, surface = recipe.make_surface(sculpt, scans)

    path = ROOT / "samples" / recipe.GAME / "content" / "models" / name / f"{name}.glb"
    save_baked_model(sculpt, game_mesh, graph, surface, recipe.MATERIALS, recipe.TEXTURE_SIZE, path)
    save_details(recipe.MATERIALS, scans, game_mesh.uv_per_m, path)
    print(
        f"[make_model] wrote {path}: {game_mesh.triangle_count:,} triangles, {game_mesh.texels_per_mm:.1f} texels per "
        f"mm, {path.stat().st_size / 1e6:.1f} MB, {time.monotonic() - started:.0f} s"
    )


if __name__ == "__main__":
    main()
