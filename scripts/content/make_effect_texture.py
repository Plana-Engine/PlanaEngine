#!/usr/bin/env python3
# /// script
# requires-python = "==3.13.*"
# dependencies = ["numba==0.68.1", "numpy==2.5.5", "pillow==13.0.0", "scipy==1.18.1"]
# ///
"""Makes the sprite sheets of a smoke or fire effect from its recipe: simulates it as a fluid and bakes the frames.

    uv run --script scripts/content/make_effect_texture.py smoke_billow_8x8 --draft

A recipe is scripts/content/effect_recipes/<name>.py: one Puff (smoke or a fireball, effect_kit/puff.py) or one Flame
(effect_kit/flame.py), whose fields say what each value does. For new smoke or fire, copy the closest recipe, change its
values and look at drafts until it is right. No outside pictures are needed, so the result has no license to mind.

--draft takes one to two minutes and writes only to scratch/effect_textures/<name>/. Without it the sheets go to
<CONTENT of the recipe>/particles/textures/ ("samples/<name>/content" for one game) in about ten minutes on four cores;
commit them with the recipe once an effect uses them. Both write scratch/effect_textures/<name>/preview.png: 16 frames
in time order, left to right and then down, as they look in front of something dark.

`uv` (`python -m pip install uv`) fetches Python and the packages on the first run. Only this script needs them: the
build, CI and the games read the committed sheets.
"""

import argparse
import importlib
import pathlib
import sys
import time

import numpy as np

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from cc0_assets import ROOT  # noqa: E402
from effect_kit.sheet import save_sheet, to_srgb  # noqa: E402

RECIPES = pathlib.Path(__file__).with_name("effect_recipes")
PREVIEW_COLUMNS = 8
PREVIEW_FRAMES = 16


def main():
    names = sorted(path.stem for path in RECIPES.glob("*.py"))
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("recipe", choices=names)
    parser.add_argument("--draft", action="store_true", help="coarse and quick, only to scratch/")
    args = parser.parse_args()
    started = time.monotonic()
    recipe = importlib.import_module(f"effect_recipes.{args.recipe}")

    scratch = ROOT / "scratch" / "effect_textures" / args.recipe
    folder = scratch if args.draft else ROOT / recipe.CONTENT / "particles" / "textures"
    for needed in (scratch, folder):
        needed.mkdir(parents=True, exist_ok=True)
    frames = recipe.RECIPE.bake(args.recipe, folder, args.draft)
    picked = np.linspace(0, len(frames) - 1, PREVIEW_FRAMES).astype(int)
    save_sheet(to_srgb(frames[picked]), PREVIEW_COLUMNS, scratch / "preview.png")
    print(f"[make_effect_texture] done in {time.monotonic() - started:.0f} s")


if __name__ == "__main__":
    main()
