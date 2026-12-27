"""Draws the same scenes with the C++ and the Rust renderer and reports how far the pictures are apart: see README.md."""

import argparse
import json
import math
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Any

import numpy as np
from engines import ROOT
from PIL import Image

Scene = dict[str, Any]
KITS = "engine://models"
GROUND = {"mesh": "engine://primitives/plane", "checker": True, "position": [0, 0, 0], "scale": [20, 1, 20]}
SPHERE, BOX, PLANE = (f"engine://primitives/{shape}" for shape in ("sphere", "box", "plane"))
SUNSET = "game://materials/toon_showcase/sky_sunset/sky_sunset.hdr"
MODELS = ROOT / "content/models"
MATERIALS = ROOT / "games/showcase/content/materials"
# Source and asset key; the key of a model follows from its file name.
COOKED: list[tuple[Path, str | None]] = [
    *((MODELS / name / f"{name}.gltf", None) for name in ("pbr_test_kit", "pbr_material_kit", "lookdev_kit")),
    (MODELS / "ual_mannequin/ual_mannequin.glb", None),
    (MODELS / "vroid_sample_a/vroid_sample_a.vrm", None),
    *((MATERIALS / f"library/{name}/maps.glb", f"game://materials/library/{name}/maps.glb") for name in ("brick", "metal")),
    (MATERIALS / "library/layer_noise.png", "game://materials/library/layer_noise.png"),
    (MATERIALS / "library/brick/clean.material.json", "game://materials/library/brick/clean"),
    (MATERIALS / "material_showcase/door_aging.png", "game://materials/material_showcase/door_aging.png"),
    (MATERIALS / "material_showcase/metal_green.material.json", "game://materials/material_showcase/metal_green"),
    *(
        (ROOT / f"content/materials/water/{name}.png", f"engine://materials/water/{name}.png")
        for name in ("foam_pattern", "ripple_slopes")
    ),
    (MATERIALS / "toon_showcase/sky_sunset/sky_sunset.hdr", SUNSET),
    (ROOT / "content/materials/water/river.material.json", "engine://materials/water/river"),
]
# Graphics devices round differently.
LARGEST_DIFFERENCE = 2
METAL = "game://materials/material_showcase/metal_green"
TOON = ["outline", "eyes_through_hair", "bangs_shadow"]
RIVER = "engine://materials/water/river"


def scene(camera: list[float], forward: list[float], objects: list[dict], **more: Any) -> Scene:
    view = {"position": camera, "forward": forward}
    return {"width": 640, "height": 360, "camera": view, "objects": [GROUND, *objects], "effects": [], **more}


def twisted_bones(count: int, turn: float = 0.04) -> list[list[float]]:
    """A little turn and shift that is different for each bone."""
    bones = []
    for index in range(count):
        sine, cosine = math.sin(turn * (index % 7)), math.cos(turn * (index % 7))
        bones.append([cosine, 0, -sine, 0, 0, 1, 0, 0, sine, 0, cosine, 0, 0.004 * (index % 5), 0, 0, 1])
    return bones


def kit(name: str, count: int, distance_m: float, height_m: float) -> Scene:
    meshes = [f"{KITS}/{name}.gltf/mesh_{index}" for index in range(count)]
    objects = [{"mesh": mesh, "position": [0, 0.02, 0]} for mesh in meshes]
    # The kits look along -Z.
    return scene([0, height_m, -distance_m], [0, -0.25, 1], objects, to_sun=[0.55, 0.8, -0.65])


def mannequin(**more: Any) -> dict:
    return {"mesh": f"{KITS}/ual_mannequin.glb/mesh_0", "position": [0, 0, 0], **more}


def girl(mesh: int, **more: Any) -> dict:
    face = {"center": [0, 1.42, 0], "forward": [0, 0, -1], "right": [1, 0, 0]}
    path = f"{KITS}/vroid_sample_a.vrm/mesh_{mesh}"
    return {"mesh": path, "position": [0, 0, 0], "character": 1, "face": face, **more}


def room(center_x: float, **more: Any) -> dict:
    """Of what lies in the two rooms of `rooms`."""
    return {"position": [center_x, 1.5, 0], "half_extents": [3.0, 1.5, 3.0], **more}


def rooms(**more: Any) -> Scene:
    """Two closed rooms beside each other, with a lamp in the first one that shines on its floor."""
    walls = [
        ([3.1, -0.1, 0], [12.6, 0.2, 6.4], [0.8, 0.8, 0.8, 1]),
        ([3.1, 3.1, 0], [12.6, 0.2, 6.4], [0.8, 0.8, 0.8, 1]),
        ([-3.1, 1.5, 0], [0.2, 3.4, 6.4], [0.8, 0.2, 0.15, 1]),
        ([3.1, 1.5, 0], [0.2, 3.4, 6.4], [0.2, 0.7, 0.2, 1]),
        ([9.3, 1.5, 0], [0.2, 3.4, 6.4], [0.8, 0.8, 0.8, 1]),
        ([3.1, 1.5, 3.1], [12.6, 3.4, 0.2], [0.8, 0.8, 0.8, 1]),
        ([3.1, 1.5, -3.1], [12.6, 3.4, 0.2], [0.8, 0.8, 0.8, 1]),
    ]
    objects = [{"mesh": BOX, "position": place, "scale": size, "tint": tint} for place, size, tint in walls]
    objects.append({"mesh": SPHERE, "position": [1.2, 0.6, -1.6], "scale": [1.2, 1.2, 1.2]})
    objects.append({"mesh": BOX, "position": [-1.3, 0.5, -1.2], "rotation": [0, 1, 0, 0.5]})
    lamp = {"type": "spot", "position": [0, 2.8, -0.5], "direction": [0, -1, 0], "intensity": 40, "range": 10}
    dark = {"sun_intensity": 0, "sky_intensity": 0, "lights": [lamp]}
    return scene([0, 1.6, 2.7], [0, -0.05, -1], objects, **{**dark, **more})


def scenes() -> dict[str, Scene]:
    whole, turned = [0, 1.1, 3.0], {"rotation": [0, 1, 0, 0.5]}
    many = [mannequin(position=[(index % 5 - 2) * 1.6, 0, -4.0 * index]) for index in range(15)]
    return {
        "materials": kit("pbr_material_kit", 12, 2.2, 0.9),
        "color_chart": kit("lookdev_kit", 28, 0.9, 1.1),
        "test_kit": kit("pbr_test_kit", 2, 2.5, 0.8),
        "sky_panorama": kit("pbr_material_kit", 12, 2.2, 0.9) | {"sky_texture": SUNSET, "sky_yaw": 0.7},
        "mirrored": scene(whole, [0, -0.1, -1], [mannequin(scale=[-1, 1, 1], **turned)]),
        "levels_of_detail": scene([0, 2.0, 5.0], [0, -0.12, -1], many, effects=["occlusion_culling"]),
        "skinned": scene(whole, [0, -0.1, -1], [mannequin(skinned=True, **turned)], bones=twisted_bones(80)),
        # The structures for rays are made from the first pose and moved into the second one.
        "traced_shadows": scene(
            whole,
            [0, -0.1, -1],
            [mannequin(skinned=True, **turned), *(girl(mesh, position=[0.9, 0, 0]) for mesh in range(3))],
            first_bones=twisted_bones(80),
            bones=twisted_bones(80, 0.08),
            to_sun=[-0.6, 0.7, 0.4],
            effects=["temporal", "ray_traced_shadows"],
            frames=4,
        ),
        "surface_code": scene(
            [0, 1.3, 3.4],
            [0, -0.3, -1],
            [
                {"mesh": BOX, "position": [-1.2, 0.5, 0], "material": "game://materials/library/brick/clean", **turned},
                {"mesh": SPHERE, "position": [0.2, 0.6, -0.4], "material": METAL},
                {"mesh": PLANE, "position": [1.4, 0.3, 0.2], "scale": [1.8, 1, 1.8], "material": RIVER},
                {"mesh": BOX, "position": [1.4, 0.1, 0.0], "scale": [0.4, 0.5, 0.4], "tint": [0.8, 0.2, 0.1, 1]},
            ],
        ),
        "probe_gi": rooms(gi_volumes=[room(0), room(6.2)], effects=["gi"], frames=40),
        "glass_reflections": kit("pbr_material_kit", 12, 2.2, 0.9)
        | {"effects": ["screen_reflections"], "frames": 8},
        "toon_morphed": scene(
            [0.1, 1.42, -0.62],
            [-0.1, -0.05, 1],
            [girl(0, morphs=[{"index": 3, "weight": 0.8}, {"index": 15, "weight": 1.0}]), girl(1), girl(2)],
            to_sun=[0.6, 0.7, -0.6],
            effects=TOON,
        ),
        "toon_rich_look": scene(
            [0.5, 1.4, -0.9],
            [-0.45, -0.1, 1],
            [girl(0), girl(1), girl(2)],
            to_sun=[-0.4, 0.9, -0.5],
            effects=[*TOON, "rich_toon_look"],
        ),
        "toon_lamp": scene(
            [0, 1.1, -2.2],
            [0, -0.1, 1],
            [girl(0), girl(1), girl(2), {"mesh": BOX, "position": [0.5, 1.3, -0.8], "scale": [0.3, 0.3, 0.3]}],
            sun_intensity=0.05,
            effects=TOON,
            lights=[
                {
                    "type": "spot",
                    "position": [1.4, 2.4, -2.2],
                    "direction": [-0.489, -0.419, 0.769],
                    "outer_cone": 0.5,
                    "color": [1, 0.8, 0.6],
                    "intensity": 30,
                    "shadows": True,
                    "toon_key": True,
                }
            ],
        ),
    }


def cook(content: Path) -> None:
    cooker = ROOT / "target/debug/plana_cooker"
    (content / "shaders").symlink_to(ROOT / "content/shaders")
    for source, key in COOKED:
        prefix = ["--prefix", key] if key else []
        command = [cooker, "--input", source, "--output", content / "cooked", *prefix]
        subprocess.run(command, check=True, capture_output=True)


def compare(name: str, folder: Path) -> str:
    cpp, rust = (np.asarray(Image.open(folder / side / f"{name}.png").convert("RGB")) for side in ("cpp", "rust"))
    if cpp.shape != rust.shape:
        return f"sizes {cpp.shape} and {rust.shape}"
    difference = np.abs(cpp.astype(np.int16) - rust).max(axis=2)
    far = difference > LARGEST_DIFFERENCE
    shown = np.concatenate([cpp, rust, np.repeat(np.minimum(difference * 16, 255)[..., None], 3, axis=2)], axis=1)
    Image.fromarray(shown.astype(np.uint8)).save(folder / f"{name}.png")
    return f"{name}: largest {difference.max()}, mean {difference.mean():.4f}, {far.mean():.3%} beyond {LARGEST_DIFFERENCE}"


def main() -> None:
    arguments = argparse.ArgumentParser(description=__doc__)
    arguments.add_argument("names", nargs="*", help="only these scenes")
    arguments.add_argument("--out", type=Path, default=ROOT / "scratch/compare")
    arguments.add_argument("--keep-cpp", action="store_true", help="take the C++ pictures of the last run")
    options = arguments.parse_args()
    folder, content = options.out / "drawn", options.out / "content"
    if not content.exists():
        content.mkdir(parents=True)
        cook(content)
    chosen = {name: value for name, value in scenes().items() if not options.names or name in options.names}
    programs = {
        "cpp": (options.out / "pictures", options.out / "content_cpp"),
        "rust": (ROOT / "target/debug/examples/pictures", content),
    }
    for side in programs:
        (folder / side).mkdir(parents=True, exist_ok=True)
    (folder / "scenes.json").write_text(json.dumps(chosen))

    def draw(side: str) -> subprocess.CompletedProcess[str]:
        command = [*programs[side], folder / "scenes.json", folder / side]
        return subprocess.run(command, capture_output=True, text=True, env=os.environ)

    with ThreadPoolExecutor() as pool:
        sides = ["rust"] if options.keep_cpp else list(programs)
        for side, done in zip(sides, pool.map(draw, sides), strict=True):
            complaints = [line for line in done.stderr.splitlines() if "WARN" in line or "ERROR" in line]
            print("\n".join(complaints[:20]))
            if done.returncode != 0:
                sys.exit(f"{side}: {done.stderr[-4000:]}")
    for name in chosen:
        print(compare(name, folder))


if __name__ == "__main__":
    main()
