#!/usr/bin/env python3
"""Captures every look-dev preset x shot (x visualization mode) in one headless engine run, to compare
a shader, lighting, exposure or post-process change before and after under the same conditions.

    python scripts/capture/lookdev_capture.py --label before  # -> scratch/lookdev/before/*.png + manifest.json
    python scripts/capture/lookdev_capture.py --label after --views Lit,WorldNormal,ScreenOcclusion
    python scripts/capture/lookdev_capture.py --label after --patch render '{"auto_exposure_enabled":false}'  # A/B
    python scripts/capture/lookdev_capture.py --label chisa --scene-dir engine://local/scenes/lookdev

Images are named <preset>_<shot>.png (Lit) or <preset>_<shot>.<view>.png; scripts/capture/lookdev_compare.py turns two
labels into a side-by-side / slider / diff page. The run is deterministic: each scene steps a fixed number of
ticks, then every shot renders `--settle` frames on the paused pose (TAA / AO history) before it is saved.

The scenes are content/scenes/lookdev_<preset>.scene.json, edited as JSON; every camera named Shot_* is a shot.
- Light values are those of real equipment, so correct the brightness with the camera, not the lights. Only the night
  moon (8 lux) is brighter than the real one, on purpose.
- The directional light of day points along the sun in its HDR sky.
- A model that must not be committed: copy the scenes to content/local/scenes/lookdev/, change the character's mesh,
  avatar and skeleton paths and the camera heights there, and pass --scene-dir.
Two levels with scanned CC0 content are built by scripts/content/fetch_material_samples.py and fetch_city_alley.py.
"""

import argparse
import json
import os
import subprocess
import sys
import time

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "content"))
from entity_uuid import entity_uuid  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PRESETS = ("day", "night", "indoor", "materials")
# The scene a script builds on this PC (fetch_material_samples.py), captured only when --presets names it.
LOCAL_PRESETS = {"material_samples": "engine://local/scenes/material_samples/material_samples.scene.json"}
VIEWS = (
    "Lit",
    "WorldNormal",
    "OrmMaterial",
    "CsmCascades",
    "ScreenOcclusion",
    "ToonRamp",
    "ToonShadow",
    "ToonFaceSdf",
    "PartRole",
    "Unlit",
    "BaseColor",
    "LightingOnly",
    "DetailLighting",
    "Roughness",
    "Metallic",
    "ShadingModel",
    "Wireframe",
    "MeshLod",
    "SceneDepth",
    "MotionVectors",
    "LightComplexity",
    "ScreenReflections",
)


def default_exe():
    names = ("plana.exe",) if os.name == "nt" else ("plana",)
    presets = ("windows-debug", "windows-release") if os.name == "nt" else ("headless-debug", "headless-release")
    for preset in presets:
        for name in names:
            path = os.path.join(ROOT, "build", preset, "bin", name)
            if os.path.isfile(path):
                return path
    return None


def git_describe():
    try:
        rev = subprocess.run(
            ["git", "-C", ROOT, "rev-parse", "--short", "HEAD"], capture_output=True, text=True, check=True
        ).stdout.strip()
        dirty = subprocess.run(
            ["git", "-C", ROOT, "status", "--porcelain", "--untracked-files=no"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout.strip()
        return rev + ("-dirty" if dirty else "")
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


def split_list(text, allowed, what):
    items = [item.strip() for item in text.split(",") if item.strip()]
    for item in items:
        if item not in allowed:
            sys.exit(f"unknown {what} '{item}' (choose from {', '.join(allowed)})")
    return items


def scene_file(content_root, scene_directory, preset):
    if not scene_directory.startswith("engine://"):
        sys.exit("--scene-dir must be an engine:// path (e.g. engine://scenes)")
    logical = LOCAL_PRESETS.get(preset, f"{scene_directory.rstrip('/')}/lookdev_{preset}.scene.json")
    return logical, os.path.join(content_root, logical[len("engine://") :])


def root_components(entity, content_root):
    """An entity's components; a prefab instance root's come from its prefab file (engine:// paths only)."""
    components = entity.get("components", {})
    path = components.get("Prefab", {}).get("path", "")
    if not path.startswith("engine://"):
        return components
    with open(os.path.join(content_root, path[len("engine://") :]), encoding="utf-8") as handle:
        return json.load(handle)["entities"][0]["components"]


def shot_cameras(path, content_root):
    """{shot: uuid} from the scene's Shot_* camera instances; a root keeps the scene's uuid."""
    with open(path, encoding="utf-8") as handle:
        scene = json.load(handle)
    cameras = {}
    for entity in scene["entities"]:
        name = entity.get("name", "")
        if name.startswith("Shot_") and "Camera" in root_components(entity, content_root):
            cameras[name[len("Shot_") :].lower()] = entity_uuid(entity)
    return cameras


def build_commands(args, content_root):
    commands = []
    images = []

    def rpc(method, params):
        commands.append({"jsonrpc": "2.0", "id": len(commands) + 1, "method": method, "params": params})

    for domain, patch in args.patch:
        rpc("tuning_patch", {"domain": domain, "patch": json.loads(patch)})
    for preset_index, preset in enumerate(args.presets):
        logical, physical = scene_file(content_root, args.scene_dir, preset)
        if not os.path.isfile(physical):
            sys.exit(f"missing scene {physical} (copy a preset scene there)")
        cameras = shot_cameras(physical, content_root)
        if preset_index > 0:
            rpc("scene_load", {"path": logical})
        rpc("sim_step", {"frames": args.warmup_ticks})
        shots = [shot for shot in cameras if not args.shots or shot in args.shots]
        if not shots:
            print(f"[lookdev_capture] {preset}: none of the shots {', '.join(args.shots)}, skipped", file=sys.stderr)
        for shot in shots:
            for other, uuid in cameras.items():
                rpc("entity_patch", {"uuid": uuid, "components": {"Camera": {"is_active": other == shot}}})
            for view in args.views:
                rpc("tuning_patch", {"domain": "render", "patch": {"visualization_mode": view}})
                for _ in range(args.settle - 1):
                    rpc("render_capture", {})
                file_name = f"{preset}_{shot}.png" if view == "Lit" else f"{preset}_{shot}.{view}.png"
                rpc("render_capture", {"output_path": f"capture/{file_name}"})
                images.append({"preset": preset, "shot": shot, "view": view, "file": file_name})
    rpc("tuning_patch", {"domain": "render", "patch": {"visualization_mode": "Lit"}})
    return commands, images


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--label", default=None, help="output folder name under --out-root (default: git short rev)")
    parser.add_argument("--out-root", default=os.path.join(ROOT, "scratch", "lookdev"))
    parser.add_argument("--exe", default=None, help="plana executable (default: first built preset under build/)")
    parser.add_argument("--content-root", default=os.path.join(ROOT, "content"))
    parser.add_argument("--scene-dir", default="engine://scenes", help="folder holding lookdev_<preset>.scene.json")
    parser.add_argument("--presets", default=",".join(PRESETS))
    parser.add_argument("--shots", default="", help="comma list of shot names (default: every Shot_* camera)")
    parser.add_argument("--views", default="Lit", help=f"comma list of {', '.join(VIEWS)}")
    parser.add_argument("--width", type=int, default=1280)
    parser.add_argument("--height", type=int, default=720)
    parser.add_argument("--warmup-ticks", type=int, default=60, help="sim ticks after each scene load")
    parser.add_argument("--settle", type=int, default=8, help="frames rendered per image, the last one saved")
    parser.add_argument(
        "--patch",
        nargs=2,
        action="append",
        default=[],
        metavar=("DOMAIN", "JSON"),
        help="tuning_patch applied before capturing (repeatable)",
    )
    args = parser.parse_args()
    args.presets = split_list(args.presets, (*PRESETS, *LOCAL_PRESETS), "preset")
    args.shots = [shot.strip().lower() for shot in args.shots.split(",") if shot.strip()]
    args.views = split_list(args.views, VIEWS, "view")
    args.settle = max(1, args.settle)

    exe = args.exe or default_exe()
    if exe is None or not os.path.isfile(exe):
        sys.exit("plana executable not found; build first or pass --exe")
    exe = os.path.abspath(exe)  # Windows CreateProcess does not resolve a relative path with directories
    content_root = os.path.abspath(args.content_root)
    label = args.label or git_describe()
    output_directory = os.path.abspath(os.path.join(args.out_root, label))
    os.makedirs(output_directory, exist_ok=True)

    commands, images = build_commands(args, content_root)
    script_path = os.path.join(output_directory, "capture.jsonl")
    with open(script_path, "w", encoding="utf-8", newline="\n") as handle:
        for command in commands:
            handle.write(json.dumps(command) + "\n")

    first_scene, _ = scene_file(content_root, args.scene_dir, args.presets[0])
    command = [
        exe,
        "--render",
        "--no-hot-reload",
        "--width",
        str(args.width),
        "--height",
        str(args.height),
        "--content-root",
        content_root,
        "--capture-dir",
        output_directory,
        "--scene",
        first_scene,
        "--frames",
        "1",
        "--rpc-file",
        script_path,
    ]
    started = time.monotonic()
    result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", errors="replace")
    elapsed = time.monotonic() - started
    with open(os.path.join(output_directory, "engine_stdout.jsonl"), "w", encoding="utf-8", newline="\n") as handle:
        handle.write(result.stdout)
    with open(os.path.join(output_directory, "engine_stderr.log"), "w", encoding="utf-8", newline="\n") as handle:
        handle.write(result.stderr)
    missing = [image["file"] for image in images if not os.path.isfile(os.path.join(output_directory, image["file"]))]
    if result.returncode != 0 or missing:
        print(
            f"[lookdev_capture] engine exit {result.returncode}, {len(missing)} image(s) missing; "
            f"see {output_directory}/engine_stdout.jsonl and engine_stderr.log",
            file=sys.stderr,
        )
        sys.exit(1)

    manifest = {
        "label": label,
        "git": git_describe(),
        "exe": os.path.relpath(exe, ROOT).replace(os.sep, "/"),
        "scene_dir": args.scene_dir,
        "width": args.width,
        "height": args.height,
        "settle": args.settle,
        "warmup_ticks": args.warmup_ticks,
        "patches": [[d, json.loads(p)] for d, p in args.patch],
        "seconds": round(elapsed, 1),
        "images": images,
    }
    with open(os.path.join(output_directory, "manifest.json"), "w", encoding="utf-8", newline="\n") as handle:
        json.dump(manifest, handle, indent=2)
        handle.write("\n")
    print(f"[lookdev_capture] {len(images)} images in {elapsed:.1f} s -> {output_directory}")


if __name__ == "__main__":
    main()
