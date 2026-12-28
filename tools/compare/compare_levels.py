"""Draws the levels of the engine and its games with the C++ and the Rust engine and reports how far the pictures are
apart: see README.md."""

import argparse
import json
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Any

import numpy as np
from compare_pictures import compare
from engines import ROOT, with_rust_libraries
from PIL import Image

SHOWCASE = (
    "campfire",
    "explosion",
    "explosion/night",
    "magic",
    "material",
    "smoke",
    "smoke/night",
    "toon",
    "ui",
    "water",
    "weather",
)
SAMPLES = ("first_person_sample", "horror_sample", "third_person_sample")
LOOKDEV = ("lookdev_day", "lookdev_indoor", "lookdev_materials", "lookdev_night")
FRAMES = 32


def levels() -> dict[str, dict[str, Any]]:
    """A level by the name of its picture. `from`, `to` and `fov_y_deg` replace its own camera."""
    paths = {name: ("", f"engine://scenes/{name}.scene.json") for name in ("default_sandbox", *LOOKDEV)}
    paths |= {name: (name, f"game://scenes/{name}.scene.json") for name in SAMPLES}
    paths["template_3d"] = ("template_3d", "game://scenes/main.scene.json")
    paths |= {name.replace("/", "_"): ("showcase", f"game://scenes/{name}.scene.json") for name in SHOWCASE}
    size = {"width": 640, "height": 360, "frames": FRAMES}
    return {name: {"game": game, "scene": scene, **size} for name, (game, scene) in paths.items()}


def link_content(folder: Path, engine: Path) -> None:
    """The content of this checkout with what is cooked in the C++ one."""
    for content in ("content", *(f"games/{game}/content" for game in ("showcase", "template_3d", *SAMPLES))):
        (folder / content).mkdir(parents=True, exist_ok=True)
        for entry in (folder / content).iterdir():
            entry.unlink()
        for source in (ROOT / ("engine/content" if content == "content" else content)).iterdir():
            if source.name != "cooked":
                (folder / content / source.name).symlink_to(source)
        (folder / content / "cooked").symlink_to(engine / content / "cooked")


def compare_series(name: str, folder: Path) -> str:
    """How far each picture of a moving level is apart, and how much each engine changed since the one before: only a
    fault of time, such as flicker or a shadow that pops, makes one engine change more than the other."""
    lines, before = [], {}
    for path in sorted((folder / "cpp").glob(f"{name}_[0-9]*.png")):
        cpp, rust = (np.asarray(Image.open(folder / side / path.name).convert("RGB"), int) for side in ("cpp", "rust"))
        apart = np.abs(cpp - rust).max(axis=2)
        line = f"  {path.stem}: {(apart > 8).mean():7.2%} of the pixels by more than 8, mean {apart.mean():.2f}"
        if before:
            changes = [np.abs(now - before[side]).mean() for side, now in (("cpp", cpp), ("rust", rust))]
            line += f"; changed by {changes[0]:.2f} and {changes[1]:.2f}"
        before = {"cpp": cpp, "rust": rust}
        lines.append(line)
    return "\n".join(lines)


def main() -> None:
    arguments = argparse.ArgumentParser(description=__doc__)
    arguments.add_argument("names", nargs="*", help="only these levels")
    arguments.add_argument("--cpp", type=Path, required=True, help="the C++ checkout, with cooked content")
    arguments.add_argument("--out", type=Path, default=ROOT / "scratch/compare")
    arguments.add_argument("--levels", type=Path, help="other levels or views than those of this file")
    arguments.add_argument("--without", nargs="+", default=[], help="effects to leave out, such as reflections")
    arguments.add_argument("--no-rays", action="store_true", help="as on a graphics card that cannot trace rays")
    arguments.add_argument("--ticks", type=int, default=0, help="ticks that run and are drawn before the picture")
    arguments.add_argument("--keep-cpp", action="store_true", help="take the C++ pictures of the last run")
    options = arguments.parse_args()
    every = json.loads(options.levels.read_text()) if options.levels else levels()
    chosen = {name: level for name, level in every.items() if not options.names or name in options.names}
    for level in chosen.values():
        level["without"] = options.without
        level["ticks"] = level.get("ticks", options.ticks)
    engine, folder, content = options.cpp.resolve(), options.out / "levels_drawn", options.out / "levels_content"
    link_content(content, engine)
    programs = {
        "cpp": (options.out / "levels", engine),
        "rust": (ROOT / "target/release/examples/levels", content),
    }

    environment = with_rust_libraries("release")
    if options.no_rays:
        environment["NO_RAYS"] = "1"

    def draw(side: str, name: str) -> str:
        program, checkout = programs[side]
        (folder / side).mkdir(parents=True, exist_ok=True)
        asked = folder / side / f"{name}.json"
        asked.write_text(json.dumps({name: chosen[name]}))
        command = [program, checkout, asked, folder / side]
        done = subprocess.run(command, capture_output=True, text=True, env=environment)
        complaints = [line for line in done.stderr.splitlines() if "WARN" in line or "ERROR" in line]
        failed = f"\n{side} FAILED: {done.stderr[-2000:]}" if done.returncode != 0 else ""
        return "\n".join(f"  {side} {line[:300]}" for line in complaints[:8]) + failed

    ok = True
    # One side at a time in each: a picture takes every core for itself.
    with ThreadPoolExecutor(2) as pool:
        for name in chosen:
            sides = ["rust"] if options.keep_cpp else list(programs)
            said = list(pool.map(draw, sides, [name] * len(sides)))
            print("\n".join(line for line in said if line), flush=True)
            if any("FAILED" in line for line in said):
                ok = False
                continue
            print(compare_series(name, folder) if "save_every" in chosen[name] else compare(name, folder), flush=True)
    sys.exit(not ok)


if __name__ == "__main__":
    main()
