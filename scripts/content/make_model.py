# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes a prop from its recipe with the Blender on this PC, without a window: sculpts it, bakes it and writes the .glb.

    <blender> --background --factory-startup --python-exit-code 1 --python <this file> -- <game>/model_recipes/crate.py

<blender> is Blender 5.0 or newer, whose own Python runs this. Look for it on the PATH and where it is usually installed:
"C:/Program Files/Blender Foundation/Blender <version>/blender.exe", "steamapps/common/Blender/blender.exe" in a Steam
library, /Applications/Blender.app/Contents/MacOS/Blender. When there is none, or only an older one, ask the person to
install it from https://www.blender.org/download/ and do not make the prop in another way.

A recipe is the shape, wear and surface of one model as code, written by an AI agent and changed until the model looks
right. It lies in model_recipes/ of the game, beside the .plana file, and its model becomes
<game>/content/models/<name>/<name>.glb with the detail textures of its materials. Read the recipe oak_barrel.py before
writing one, and hand_winch.py for a machine of many parts: they are in model_recipes/ beside this file in an installed
engine, and in samples/showcase/model_recipes/ of the source. Look at photos of the real thing first and take the sizes
of the parts from it: the script compares them with what the recipe built, and stops before the long bake when a part has
another size, floats or reaches deep into another. An engine with the game open cooks the model and swaps it in by
itself; the first time, place it with a prefab. Look at it with render_turnaround and have new agents, who have not seen
the recipe, name its worst flaws beside a photo of the real thing.

It suits hard props and architecture at a middle distance, not close-ups, characters or plants. A run takes about three
minutes on four cores.

The first run downloads scipy and Pillow (make_model_requirements.txt) and each recipe its scans, all with a pinned
hash, to the folder where Plana Engine keeps the person's data. Blender's own folder stays as it is.
"""

import argparse
import importlib.util
import os
import pathlib
import subprocess
import sys
import time

import bpy

OLDEST_BLENDER = (5, 0, 0)
REQUIREMENTS = pathlib.Path(__file__).with_name("make_model_requirements.txt")


def downloads_folder():
    """In the folder that user_data_folder of engine/platform/src/file_system.rs names."""
    if sys.platform == "win32":
        base = pathlib.Path(os.environ["LOCALAPPDATA"])
    else:
        base = pathlib.Path(os.environ.get("XDG_DATA_HOME") or pathlib.Path.home() / ".local" / "share")
    return base / "plana" / "model_making"


def add_packages(downloads):
    """Blender's Python has numpy and pip, but not the other packages that the kit needs."""
    folder = downloads / f"python{sys.version_info.major}.{sys.version_info.minor}"
    done = folder / REQUIREMENTS.name  # copied last, so that a download that broke off starts again
    if not done.is_file() or done.read_bytes() != REQUIREMENTS.read_bytes():
        print(f"[make_model] downloading scipy and Pillow to {folder}")
        options = [
            "--no-deps",
            "--only-binary",
            ":all:",
            "--require-hashes",
            "--upgrade",
            "--disable-pip-version-check",
        ]
        pip = [sys.executable, "-I", "-m", "pip", "install", *options, "--target", folder, "-r", REQUIREMENTS]
        subprocess.run(pip, check=True)
        done.write_bytes(REQUIREMENTS.read_bytes())
    sys.path.append(str(folder))


def load_recipe(path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    recipe = importlib.util.module_from_spec(spec)
    sys.modules[path.stem] = recipe  # dataclasses look their module up
    spec.loader.exec_module(recipe)
    return recipe


def main():
    parser = argparse.ArgumentParser(prog="make_model.py", description="Makes the model of a recipe.")
    parser.add_argument("recipe", type=pathlib.Path, help="<game>/model_recipes/<name>.py")
    path = parser.parse_args(sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []).recipe.resolve()
    if bpy.app.version < OLDEST_BLENDER:
        sys.exit(f"[make_model] this is Blender {bpy.app.version_string}: 5.0 or newer is needed")
    game = path.parent.parent
    if not path.is_file() or path.parent.name != "model_recipes" or not any(game.glob("*.plana")):
        sys.exit(f"[make_model] {path} is no recipe in the model_recipes folder of a game")
    started = time.monotonic()
    downloads = downloads_folder()
    add_packages(downloads)
    sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
    sys.path.insert(0, str(pathlib.Path(__file__).parent))
    from cc0_assets import download_all
    from model_kit.bake import make_game_mesh, save_baked_model
    from model_kit.detail import save_details
    from model_kit.surface import ScanImages

    recipe = load_recipe(path)
    name = path.stem
    download_all(recipe.SCANS.values(), downloads)

    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.context.scene.render.engine = "CYCLES"
    bpy.context.scene.cycles.device = "CPU"
    scans = {key: ScanImages(scan, downloads) for key, scan in recipe.SCANS.items()}
    sculpt = recipe.make_sculpt(scans)
    print(f"[make_model] sculpted {len(sculpt.points):,} points")
    game_mesh = make_game_mesh(sculpt, name, recipe.TEXTURE_SIZE)
    graph, surface = recipe.make_surface(sculpt, scans)

    model = game / "content" / "models" / name / f"{name}.glb"
    save_baked_model(sculpt, game_mesh, graph, surface, recipe.MATERIALS, recipe.TEXTURE_SIZE, model)
    save_details(recipe.MATERIALS, scans, game_mesh.uv_per_m, model)
    print(
        f"[make_model] wrote {model}: {game_mesh.triangle_count:,} triangles, {game_mesh.texels_per_mm:.1f} texels per "
        f"mm, {model.stat().st_size / 1e6:.1f} MB, {time.monotonic() - started:.0f} s"
    )


if __name__ == "__main__":
    main()
